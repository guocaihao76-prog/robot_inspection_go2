cmake_minimum_required(VERSION 3.8)
project(quadruped_explorer)

if(NOT CMAKE_CXX_STANDARD)
  set(CMAKE_CXX_STANDARD 17)
endif()

find_package(ament_cmake REQUIRED)
find_package(rclcpp REQUIRED)
find_package(rclcpp_action REQUIRED)
find_package(nav2_msgs REQUIRED)
find_package(nav_msgs REQUIRED)
find_package(geometry_msgs REQUIRED)
find_package(tf2 REQUIRED)
find_package(tf2_ros REQUIRED)
find_package(slam_toolbox REQUIRED)

add_executable(explore_node src/explore_node.cpp)
ament_target_dependencies(explore_node
  rclcpp rclcpp_action nav2_msgs nav_msgs geometry_msgs tf2 tf2_ros slam_toolbox)

install(TARGETS explore_node
  DESTINATION lib/${PROJECT_NAME})

ament_package()
