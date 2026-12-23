cmake_minimum_required(VERSION 3.16)
project(factory_inspection LANGUAGES C CXX)

find_package(action_msgs REQUIRED)
find_package(ament_cmake REQUIRED)
find_package(geometry_msgs REQUIRED)
find_package(nav2_msgs REQUIRED)
find_package(nlohmann_json REQUIRED)
find_package(rclcpp REQUIRED)
find_package(rclcpp_action REQUIRED)
find_package(rosidl_default_generators REQUIRED)
find_package(Threads REQUIRED)

rosidl_generate_interfaces(${PROJECT_NAME}
  "action/InspectPoint.action"
  "srv/GetObservation.srv"
  DEPENDENCIES action_msgs geometry_msgs)
add_subdirectory(inspection_storage)

add_executable(inspection_node src/inspection_node.cpp)
target_compile_features(inspection_node PRIVATE cxx_std_17)
ament_target_dependencies(inspection_node geometry_msgs nav2_msgs rclcpp rclcpp_action)
rosidl_get_typesupport_target(inspection_typesupport ${PROJECT_NAME} "rosidl_typesupport_cpp")
target_link_libraries(inspection_node inspection_storage nlohmann_json::nlohmann_json
  Threads::Threads "${inspection_typesupport}")

install(TARGETS inspection_node DESTINATION lib/${PROJECT_NAME})
install(DIRECTORY data DESTINATION share/${PROJECT_NAME})
ament_export_dependencies(rosidl_default_runtime)
ament_package()
