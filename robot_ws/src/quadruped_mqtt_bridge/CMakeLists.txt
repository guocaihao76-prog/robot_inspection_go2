cmake_minimum_required(VERSION 3.8)
project(quadruped_mqtt_bridge)

if(NOT CMAKE_CXX_STANDARD)
  set(CMAKE_CXX_STANDARD 17)
endif()

find_package(ament_cmake REQUIRED)
find_package(rclcpp REQUIRED)
find_package(rclcpp_action REQUIRED)
find_package(nav2_msgs REQUIRED)
find_package(factory_inspection REQUIRED)
find_package(sensor_msgs REQUIRED)
find_package(std_msgs REQUIRED)
find_package(geometry_msgs REQUIRED)
find_package(cv_bridge REQUIRED)
find_package(nlohmann_json REQUIRED)
find_library(MOSQUITTO_LIB mosquitto REQUIRED)
find_package(PkgConfig REQUIRED)
pkg_check_modules(GST REQUIRED gstreamer-1.0 gstreamer-app-1.0)

add_executable(mqtt_bridge_node src/mqtt_bridge_node.cpp)
ament_target_dependencies(mqtt_bridge_node
  rclcpp rclcpp_action nav2_msgs factory_inspection sensor_msgs std_msgs geometry_msgs cv_bridge nlohmann_json)
target_include_directories(mqtt_bridge_node PRIVATE ${GST_INCLUDE_DIRS})
target_link_libraries(mqtt_bridge_node ${MOSQUITTO_LIB} ${GST_LIBRARIES})

install(TARGETS mqtt_bridge_node
  DESTINATION lib/${PROJECT_NAME})

install(PROGRAMS scripts/ptt.sh
  DESTINATION lib/${PROJECT_NAME})

ament_package()
