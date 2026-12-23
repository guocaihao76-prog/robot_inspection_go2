import os

from ament_index_python.packages import get_package_share_directory
from launch import LaunchDescription
from launch.actions import DeclareLaunchArgument, ExecuteProcess, GroupAction, IncludeLaunchDescription, SetEnvironmentVariable, TimerAction
from launch.conditions import IfCondition, UnlessCondition
from launch.launch_description_sources import PythonLaunchDescriptionSource
from launch.substitutions import Command, LaunchConfiguration, PythonExpression
from launch_ros.actions import Node
from launch_ros.substitutions import FindPackageShare
from launch.substitutions import PathJoinSubstitution


def generate_launch_description():
    pkg_share = get_package_share_directory('quadruped_sim')
    xacro_file = os.path.join(pkg_share, 'urdf', 'quadruped_champ.urdf.xacro')
    joints_config = os.path.join(pkg_share, 'config', 'joints.yaml')
    links_config = os.path.join(pkg_share, 'config', 'links.yaml')
    gait_config = os.path.join(pkg_share, 'config', 'gait.yaml')

    # ---------- 参数 ----------
    world_arg = DeclareLaunchArgument(
        'world',
        default_value=os.path.join(pkg_share, 'worlds', 'factory.sdf'),
        description='gz-sim 世界文件名或完整路径')
    teleop_arg = DeclareLaunchArgument(
        'teleop', default_value='false',
        description='是否在新 xterm 窗口里启动 teleop_twist_keyboard（需要 xterm）')
    rviz_arg = DeclareLaunchArgument(
        'rviz', default_value='true',
        description='是否启动 RViz 可视化')
    gz_gui_arg = DeclareLaunchArgument(
        'gz_gui', default_value='true',
        description='是否显示 Gazebo GUI（false 则以 -s 无头模式运行，虚拟机省 CPU）')
    explore_arg = DeclareLaunchArgument(
        'explore', default_value='true',
        description='是否启动自主探索节点（探索完毕自动保存地图后退出）')
    mqtt_arg = DeclareLaunchArgument(
        'mqtt', default_value='true',
        description='是否启动 MQTT 看板桥接节点')
    mqtt_broker_arg = DeclareLaunchArgument(
        'mqtt_broker', default_value='192.168.4.181',
        description='MQTT Broker 地址（看板所在机器的 broker）')
    voice_arg = DeclareLaunchArgument(
        'voice', default_value='true',
        description='是否开启语音链路（麦克风按键说话 + piper TTS 播报）')
    stream_push_url_arg = DeclareLaunchArgument(
        'stream_push_url', default_value='',
        description='RTSP 推流地址，如 rtsp://192.168.4.181:8554/cam/QB-01（留空关闭推流，只用 MQTT-JPEG 帧）')
    stream_play_url_arg = DeclareLaunchArgument(
        'stream_play_url', default_value='',
        description='看板拉流地址，如 http://192.168.4.181:8889/cam/QB-01（随遥测上报给看板）')

    inspection_arg = DeclareLaunchArgument(
        'inspection', default_value='false',
        description='使用保存地图和锅炉单测点回放巡检')
    inspection_map_arg = DeclareLaunchArgument(
        'inspection_map', default_value=os.path.join(pkg_share, 'maps', 'factory_map.yaml'))
    inspection_replay_arg = DeclareLaunchArgument(
        'inspection_replay', default_value=PathJoinSubstitution([
            FindPackageShare('factory_inspection'), 'data', 'boiler_replay.json']))
    inspection_dir_arg = DeclareLaunchArgument(
        'inspection_data_dir',
        default_value=os.path.join(os.path.expanduser('~'), '.ros', 'factory_inspection'))

    # ---------- robot_state_publisher（xacro -> robot_description） ----------
    robot_state_publisher = Node(
        package='robot_state_publisher',
        executable='robot_state_publisher',
        parameters=[{'robot_description': Command(['xacro ', xacro_file])}],
        output='screen')

    # ---------- Gazebo (gz sim) ----------
    gz_sim = IncludeLaunchDescription(
        PythonLaunchDescriptionSource(
            os.path.join(get_package_share_directory('ros_gz_sim'),
                         'launch', 'gz_sim.launch.py')),
        launch_arguments={
            'gz_args': [
                PythonExpression([
                    "'-r ' if '", LaunchConfiguration('gz_gui'), "' == 'true' else '-r -s '"]),
                LaunchConfiguration('world')],
        }.items())

    # ---------- 生成机器人 ----------
    # 注意：直接用 -topic robot_description(URDF) 生成的传感器在 ogre1 下会渲染黑屏，
    # 必须先 gz sdf -p 转成 SDF 再 spawn（gz-sim8 的已知行为差异）
    spawn = ExecuteProcess(
        cmd=['bash', '-c',
             f'xacro {xacro_file} > /tmp/quadruped_spawn.urdf && '
             'gz sdf -p /tmp/quadruped_spawn.urdf > /tmp/quadruped_spawn.sdf && '
             'ros2 run ros_gz_sim create -file /tmp/quadruped_spawn.sdf '
             '-name quadruped -z 0.62'],
        output='screen')

    # ---------- ROS <-> Gazebo 话题桥 ----------
    bridge_topics = [
        # 关节状态：Gazebo -> ROS（供 robot_state_publisher 发 TF）
        '/world/factory/model/quadruped/joint_state@sensor_msgs/msg/JointState[gz.msgs.Model',
        # IMU：Gazebo -> ROS
        '/imu/data@sensor_msgs/msg/Imu[gz.msgs.IMU',
        # 位姿真值：Gazebo -> ROS（供 odom_tf_relay 广播 odom->base_footprint）
        '/model/quadruped/pose@geometry_msgs/msg/PoseStamped[gz.msgs.Pose',
        # 仿真时钟：Gazebo -> ROS（虚拟机 RTF < 1，CHAMP 步态相位必须用 sim time）
        '/clock@rosgraph_msgs/msg/Clock[gz.msgs.Clock',
        # 激光雷达：Gazebo -> ROS
        '/scan@sensor_msgs/msg/LaserScan[gz.msgs.LaserScan',
        # 深度相机：Gazebo -> ROS（彩色图、深度图、点云、相机内参）
        '/depth_camera/image@sensor_msgs/msg/Image[gz.msgs.Image',
        '/depth_camera/depth_image@sensor_msgs/msg/Image[gz.msgs.Image',
        '/depth_camera/points@sensor_msgs/msg/PointCloud2[gz.msgs.PointCloudPacked',
        '/depth_camera/camera_info@sensor_msgs/msg/CameraInfo[gz.msgs.CameraInfo',
    ]
    # 12 个关节位置指令：ROS -> Gazebo
    for leg in ('fl', 'fr', 'rl', 'rr'):
        for part in ('abduction', 'hip', 'knee'):
            bridge_topics.append(
                f'/model/quadruped/joint/{leg}_{part}_joint/cmd_pos'
                '@std_msgs/msg/Float64]gz.msgs.Double')

    # 桥接延迟启动：gz-transport 在发布者刚出现时发现不稳定（早期匹配会永久收不到数据），
    # 等世界+机器人起来后延时 15s 再起桥
    bridge = TimerAction(
        period=15.0,
        actions=[Node(
            package='ros_gz_bridge',
            executable='parameter_bridge',
            arguments=bridge_topics,
            remappings=[
                ('/world/factory/model/quadruped/joint_state', '/joint_states'),
            ],
            output='screen')])

    # ---------- CHAMP 步态控制器 ----------
    quadruped_controller = Node(
        package='champ_base',
        executable='quadruped_controller_node',
        output='screen',
        parameters=[
            {'use_sim_time': True},
            # gazebo=false 以便发布步态相位作为 foot_contacts 供状态估计用；
            # publish_joint_states=false 避免与 gz 桥接的 /joint_states 冲突
            {'gazebo': False},
            {'publish_joint_states': False},
            {'publish_joint_control': True},
            {'publish_foot_contacts': True},
            {'joint_controller_topic': 'joint_group_position_controller/command'},
            {'urdf': Command(['xacro ', xacro_file])},
            joints_config,
            links_config,
            gait_config,
        ],
        remappings=[('/cmd_vel/smooth', '/cmd_vel')])

    state_estimation = Node(
        package='champ_base',
        executable='state_estimation_node',
        output='screen',
        parameters=[
            {'use_sim_time': True},
            {'orientation_from_imu': True},
            {'urdf': Command(['xacro ', xacro_file])},
            joints_config,
            links_config,
            gait_config,
        ])

    # ---------- JointTrajectory -> 12 路 cmd_pos 适配 ----------
    trajectory_relay = Node(
        package='quadruped_sim',
        executable='trajectory_relay',
        output='screen')

    # ---------- 键盘遥控（可选，需要 xterm） ----------
    # 输出重映射到 /cmd_vel_teleop，经 cmd_vel_filter 斜坡后再进 /cmd_vel
    teleop = Node(
        package='teleop_twist_keyboard',
        executable='teleop_twist_keyboard',
        prefix='xterm -e',
        remappings=[('cmd_vel', 'cmd_vel_teleop')],
        condition=IfCondition(LaunchConfiguration('teleop')))

    # ---------- cmd_vel 分级停止滤波器（1 类/2 类停止） ----------
    cmd_vel_filter = Node(
        package='quadruped_sim',
        executable='cmd_vel_filter',
        parameters=[{'use_sim_time': True}])

    # ---------- odom->base_footprint TF（relay 用 gz 位姿真值，URDF 根是 base_link，补静态变换） ----------
    footprint_tf = Node(
        package='tf2_ros',
        executable='static_transform_publisher',
        arguments=['--x', '0', '--y', '0', '--z', '0.5',
                   '--roll', '0', '--pitch', '0', '--yaw', '0',
                   '--frame-id', 'base_footprint', '--child-frame-id', 'base_link'],
        parameters=[{'use_sim_time': True}])

    # ---------- 用 gz 位姿真值广播 odom->base_footprint（腿部里程计漂移太大） ----------
    odom_tf_relay = Node(
        package='quadruped_sim',
        executable='odom_tf_relay',
        parameters=[{'use_sim_time': True}])

    # ---------- 自主探索（frontier -> Nav2，探完保存地图后自动退出） ----------
    explorer = Node(
        package='quadruped_explorer',
        executable='explore_node',
        parameters=[{'use_sim_time': True}],
        condition=IfCondition(LaunchConfiguration('explore')),
        output='screen')

    # ---------- MQTT 看板桥（遥测/相机/指令/任务/模拟设施；墙钟运行，不用 sim time） ----------
    mqtt_bridge = Node(
        package='quadruped_mqtt_bridge',
        executable='mqtt_bridge_node',
        parameters=[{
            'broker_host': LaunchConfiguration('mqtt_broker'),
            'voice_enabled': LaunchConfiguration('voice'),
            'stream_push_url': LaunchConfiguration('stream_push_url'),
            'stream_play_url': LaunchConfiguration('stream_play_url'),
        }],
        condition=IfCondition(LaunchConfiguration('mqtt')),
        output='screen')

    # ---------- RViz ----------
    rviz = Node(
        package='rviz2',
        executable='rviz2',
        arguments=['-d', os.path.join(pkg_share, 'rviz', 'quadruped.rviz')],
        parameters=[{'use_sim_time': True}],
        condition=IfCondition(LaunchConfiguration('rviz')),
        output='screen')

    # ---------- SLAM（slam_toolbox 在线建图，发布 map -> odom；用官方 launch 以自动激活生命周期） ----------
    slam = IncludeLaunchDescription(
        PythonLaunchDescriptionSource(
            os.path.join(get_package_share_directory('slam_toolbox'),
                         'launch', 'online_async_launch.py')),
        launch_arguments={
            'use_sim_time': 'true',
            'slam_params_file': os.path.join(pkg_share, 'config', 'slam.yaml'),
        }.items())

    localization = IncludeLaunchDescription(
        PythonLaunchDescriptionSource(
            os.path.join(get_package_share_directory('nav2_bringup'),
                         'launch', 'localization_launch.py')),
        launch_arguments={
            'map': LaunchConfiguration('inspection_map'),
            'use_sim_time': 'true',
            'params_file': os.path.join(pkg_share, 'config', 'nav2.yaml'),
            'autostart': 'true',
            'use_composition': 'false',
        }.items(),
        condition=IfCondition(LaunchConfiguration('inspection')))

    inspection_node = Node(
        package='factory_inspection',
        executable='inspection_node',
        parameters=[{
            'use_sim_time': True,
            'replay_file': LaunchConfiguration('inspection_replay'),
            'data_directory': LaunchConfiguration('inspection_data_dir'),
        }],
        condition=IfCondition(LaunchConfiguration('inspection')),
        output='screen')

    # ---------- Nav2 导航（定位由 SLAM 或 AMCL 提供） ----------
    nav2 = IncludeLaunchDescription(
        PythonLaunchDescriptionSource(
            os.path.join(get_package_share_directory('nav2_bringup'),
                         'launch', 'navigation_launch.py')),
        launch_arguments={
            'use_sim_time': 'true',
            'params_file': os.path.join(pkg_share, 'config', 'nav2.yaml'),
        }.items())

    return LaunchDescription([
        # VMware/虚拟机无 3D 加速时用 Mesa 软件渲染，否则 Gazebo GUI 会因 OpenGL 3.3 崩溃
        SetEnvironmentVariable('LIBGL_ALWAYS_SOFTWARE', '1'),
        # 服务端传感器渲染走 EGL surfaceless 平台，避免选到不支持 GL3.3 的 VMware 设备
        SetEnvironmentVariable('EGL_PLATFORM', 'surfaceless'),
        world_arg,
        teleop_arg,
        rviz_arg,
        gz_gui_arg,
        explore_arg,
        mqtt_arg,
        mqtt_broker_arg,
        voice_arg,
        stream_push_url_arg,
        stream_play_url_arg,
        inspection_arg,
        inspection_map_arg,
        inspection_replay_arg,
        inspection_dir_arg,
        robot_state_publisher,
        gz_sim,
        spawn,
        bridge,
        quadruped_controller,
        state_estimation,
        trajectory_relay,
        teleop,
        cmd_vel_filter,
        footprint_tf,
        odom_tf_relay,
        GroupAction(
            condition=UnlessCondition(LaunchConfiguration('inspection')),
            actions=[slam, explorer]),
        localization,
        nav2,
        inspection_node,
        mqtt_bridge,
        rviz,
    ])
