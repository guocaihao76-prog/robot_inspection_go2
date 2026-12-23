"""Relay CHAMP JointTrajectory output to per-joint gz-sim cmd_pos topics.

CHAMP's quadruped_controller publishes trajectory_msgs/JointTrajectory
(default topic: joint_group_position_controller/command).  Our Gazebo model
uses one gz-sim JointPositionController plugin per joint, each listening on
/model/quadruped/joint/<joint_name>/cmd_pos (std_msgs/Float64 on the ROS
side).  This node forwards every commanded joint position to the matching
topic; joint names are taken from the JointTrajectory message itself, so the
mapping is whatever CHAMP got from joints.yaml (i.e. our URDF joint names).
"""

import rclpy
from rclpy.node import Node
from std_msgs.msg import Float64
from trajectory_msgs.msg import JointTrajectory


class TrajectoryRelay(Node):
    def __init__(self):
        super().__init__('trajectory_relay')
        self.declare_parameter('input_topic',
                               'joint_group_position_controller/command')
        self.declare_parameter('topic_prefix', '/model/quadruped/joint/')
        self.declare_parameter('topic_suffix', '/cmd_pos')

        input_topic = self.get_parameter('input_topic').value
        self._prefix = self.get_parameter('topic_prefix').value
        self._suffix = self.get_parameter('topic_suffix').value

        self._relay_pubs = {}
        self._subscription = self.create_subscription(
            JointTrajectory, input_topic, self._callback, 10)
        self.get_logger().info(
            f'Relaying {input_topic} -> {self._prefix}<joint>{self._suffix}')

    def _callback(self, msg: JointTrajectory):
        if not msg.points:
            return
        positions = msg.points[0].positions
        for name, position in zip(msg.joint_names, positions):
            publisher = self._relay_pubs.get(name)
            if publisher is None:
                publisher = self.create_publisher(
                    Float64, f'{self._prefix}{name}{self._suffix}', 10)
                self._relay_pubs[name] = publisher
            publisher.publish(Float64(data=float(position)))


def main(args=None):
    rclpy.init(args=args)
    node = TrajectoryRelay()
    try:
        rclpy.spin(node)
    except KeyboardInterrupt:
        pass
    finally:
        node.destroy_node()
        rclpy.shutdown()


if __name__ == '__main__':
    main()
