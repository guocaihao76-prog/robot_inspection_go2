"""cmd_vel 分级停止滤波器（工业停止类别 1 类/2 类的仿真实现）。

teleop 不直发 /cmd_vel，而是发 /cmd_vel_teleop，经本节点限速斜坡后输出：
- 正常加减速（含 teleop 按 k 停）：0.4s 斜坡 —— 2 类停止（受控减速、保持上电）
- MQTT estop（/estop_soft=true）：0.2s 快速斜坡到 0 并锁存 —— 1 类停止
  （受控快速减速后停住；锁存期间忽略 teleop 输入，持续发布 0 压制其他源）
- /estop_soft=false（resume）解锁。
MQTT cancel 不走这里：Nav2 目标撤销后 velocity_smoother 自带的减速斜坡
已经是 2 类停止，无需重复实现。

时间基准用 sim time，与 CHAMP 步态相位同一时钟（虚拟机 RTF<1）。
"""

import rclpy
from rclpy.node import Node
from rclpy.qos import QoSProfile, DurabilityPolicy
from geometry_msgs.msg import Twist
from std_msgs.msg import Bool

# 各轴上限（与 config/gait.yaml 一致），斜坡速率 = 上限 / 斜坡时间
MAX_VX, MAX_VY, MAX_WZ = 0.5, 0.3, 1.2
RAMP_NORMAL = 0.4   # 2 类：平缓斜坡（秒）
RAMP_ESTOP = 0.2    # 1 类：快速斜坡（秒）
RATE_HZ = 50.0


class CmdVelFilter(Node):

    def __init__(self):
        super().__init__('cmd_vel_filter')
        self._pub = self.create_publisher(Twist, '/cmd_vel', 10)
        self.create_subscription(Twist, '/cmd_vel_teleop', self._cmd_cb, 10)
        # transient_local：晚启动的订阅端也能拿到最近一次 estop 状态
        self.create_subscription(
            Bool, '/estop_soft', self._estop_cb,
            QoSProfile(depth=1, durability=DurabilityPolicy.TRANSIENT_LOCAL))
        self._target = Twist()      # 目标速度（最近一次 teleop 指令）
        self._current = Twist()     # 当前斜坡输出
        self._estop = False         # 1 类停止锁存
        self._need_final_zero = False
        self.create_timer(1.0 / RATE_HZ, self._tick)

    def _cmd_cb(self, msg: Twist):
        if not self._estop:         # 锁存期间忽略 teleop 输入
            self._target = msg

    def _estop_cb(self, msg: Bool):
        if msg.data:
            self._target = Twist()   # 清掉旧目标，resume 后不会突然恢复运动
        self._estop = msg.data

    @staticmethod
    def _approach(cur: float, tgt: float, rate: float, dt: float) -> float:
        diff = tgt - cur
        step = rate * dt
        if abs(diff) <= step:
            return tgt
        return cur + step if diff > 0 else cur - step

    def _tick(self):
        dt = 1.0 / RATE_HZ
        ramp = RAMP_ESTOP if self._estop else RAMP_NORMAL
        tgt = Twist() if self._estop else self._target
        c, t = self._current, tgt
        c.linear.x = self._approach(c.linear.x, t.linear.x, MAX_VX / ramp, dt)
        c.linear.y = self._approach(c.linear.y, t.linear.y, MAX_VY / ramp, dt)
        c.angular.z = self._approach(c.angular.z, t.angular.z, MAX_WZ / ramp, dt)

        settled = (c == t)
        if self._estop:
            self._pub.publish(c)    # 锁存期间持续发 0，压制其他 cmd_vel 源
            self._need_final_zero = False
        elif not settled or abs(t.linear.x) > 1e-6 or abs(t.linear.y) > 1e-6 \
                or abs(t.angular.z) > 1e-6:
            self._pub.publish(c)
            self._need_final_zero = True
        elif self._need_final_zero:  # 斜坡刚落到 0，补最后一帧后静默
            self._pub.publish(c)
            self._need_final_zero = False


def main():
    rclpy.init()
    rclpy.spin(CmdVelFilter())
    rclpy.shutdown()
