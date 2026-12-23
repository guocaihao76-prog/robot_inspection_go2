"""odom -> base_footprint 的 TF 广播，数据源为 gz 位姿真值。

CHAMP 腿部里程计（/odom/raw）把步幅-打滑耦合误差积分进去，行走时位置
会严重漂移（实测漂移出 20x14m 厂区），导致障碍标记错位、代价地图被
无法清除的旧标记堆成大团。仿真里 gz 位姿是无噪声真值，直接用作 odom。
base_footprint 按 2D 惯例只保留 yaw、z=0，保证激光扫描投影水平。
"""

import math

import rclpy
from rclpy.node import Node
from geometry_msgs.msg import PoseStamped, TransformStamped
from tf2_ros import TransformBroadcaster


class OdomTfRelay(Node):

    def __init__(self):
        super().__init__('odom_tf_relay')
        self._broadcaster = TransformBroadcaster(self)
        self.create_subscription(
            PoseStamped, '/model/quadruped/pose', self._pose_cb, 10)

    def _pose_cb(self, msg: PoseStamped):
        q = msg.pose.orientation
        yaw = math.atan2(2.0 * (q.w * q.z + q.x * q.y),
                         1.0 - 2.0 * (q.y * q.y + q.z * q.z))
        tf = TransformStamped()
        tf.header.stamp = msg.header.stamp
        tf.header.frame_id = 'odom'
        tf.child_frame_id = 'base_footprint'
        tf.transform.translation.x = msg.pose.position.x
        tf.transform.translation.y = msg.pose.position.y
        tf.transform.translation.z = 0.0
        tf.transform.rotation.z = math.sin(yaw / 2.0)
        tf.transform.rotation.w = math.cos(yaw / 2.0)
        self._broadcaster.sendTransform(tf)


def main(args=None):
    rclpy.init(args=args)
    node = OdomTfRelay()
    try:
        rclpy.spin(node)
    except KeyboardInterrupt:
        pass
    finally:
        node.destroy_node()
        rclpy.shutdown()


if __name__ == '__main__':
    main()
