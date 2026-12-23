// 基于边界（frontier）的自主探索节点。
//
// 流程：订阅 /map -> BFS 找自由空间与未知区域的边界聚类 -> 选离机器人
// 最近且未被拉黑的边界 -> 通过 Nav2 NavigateToPose 走过去 -> 循环。
// 找不到边界（图探完）后调用 /slam_toolbox/save_map 保存地图并退出。

#include <algorithm>
#include <cmath>
#include <queue>
#include <string>
#include <vector>

#include "geometry_msgs/msg/pose_stamped.hpp"
#include "nav2_msgs/action/navigate_to_pose.hpp"
#include "nav_msgs/msg/occupancy_grid.hpp"
#include "rclcpp/rclcpp.hpp"
#include "rclcpp_action/rclcpp_action.hpp"
#include "slam_toolbox/srv/save_map.hpp"
#include "tf2_ros/buffer.h"
#include "tf2_ros/transform_listener.h"

class ExploreNode : public rclcpp::Node
{
public:
  using NavigateToPose = nav2_msgs::action::NavigateToPose;
  using GoalHandle = rclcpp_action::ClientGoalHandle<NavigateToPose>;

  ExploreNode() : Node("quadruped_explorer")
  {
    declare_parameter("min_frontier_cells", 8);      // 边界聚类至少 8 格（0.4m）
    declare_parameter("blacklist_radius", 0.6);      // 失败目标拉黑半径（m）
    declare_parameter("save_path", "/home/chen/Documents/class9/maps/factory_map");
    declare_parameter("map_topic", "/map");
    declare_parameter("robot_frame", "base_footprint");
    declare_parameter("map_frame", "map");

    map_sub_ = create_subscription<nav_msgs::msg::OccupancyGrid>(
      get_parameter("map_topic").as_string(), rclcpp::QoS(1).transient_local(),
      [this](nav_msgs::msg::OccupancyGrid::SharedPtr msg) { map_ = *msg; have_map_ = true; });

    nav_client_ = rclcpp_action::create_client<NavigateToPose>(this, "navigate_to_pose");
    save_client_ = create_client<slam_toolbox::srv::SaveMap>("/slam_toolbox/save_map");
    tf_buffer_ = std::make_unique<tf2_ros::Buffer>(get_clock());
    tf_listener_ = std::make_shared<tf2_ros::TransformListener>(*tf_buffer_);

    timer_ = create_wall_timer(std::chrono::seconds(3), [this] { tick(); });
    RCLCPP_INFO(get_logger(), "探索节点启动，等待地图与 Nav2...");
  }

private:
  struct Frontier
  {
    double x, y;   // 聚类中心（世界坐标）
    int cells;
  };

  void tick()
  {
    if (done_ || navigating_) {
      return;
    }
    if (!have_map_) {
      RCLCPP_INFO_THROTTLE(get_logger(), *get_clock(), 10000, "等待 /map ...");
      return;
    }
    if (!nav_client_->wait_for_action_server(std::chrono::seconds(0))) {
      RCLCPP_INFO_THROTTLE(get_logger(), *get_clock(), 10000, "等待 navigate_to_pose action ...");
      return;
    }

    double rx, ry;
    if (!robotPose(rx, ry)) {
      RCLCPP_WARN_THROTTLE(get_logger(), *get_clock(), 10000, "TF 拿不到机器人位置");
      return;
    }

    auto frontiers = findFrontiers(rx, ry);
    if (frontiers.empty()) {
      ++empty_rounds_;
      RCLCPP_INFO(get_logger(), "未发现边界 (%d/2)", empty_rounds_);
      if (empty_rounds_ >= 2) {
        finish();
      }
      return;
    }
    empty_rounds_ = 0;

    // 最近优先，跳过拉黑名单附近的目标
    std::sort(frontiers.begin(), frontiers.end(), [rx, ry](const Frontier & a, const Frontier & b) {
        return std::hypot(a.x - rx, a.y - ry) < std::hypot(b.x - rx, b.y - ry);
      });
    for (const auto & f : frontiers) {
      if (blacklisted(f.x, f.y)) {
        continue;
      }
      sendGoal(f.x, f.y, rx, ry);
      return;
    }
    RCLCPP_INFO(get_logger(), "剩余边界都在黑名单里，探索结束");
    finish();
  }

  bool robotPose(double & x, double & y)
  {
    try {
      auto tf = tf_buffer_->lookupTransform(
        get_parameter("map_frame").as_string(),
        get_parameter("robot_frame").as_string(), tf2::TimePointZero);
      x = tf.transform.translation.x;
      y = tf.transform.translation.y;
      return true;
    } catch (const tf2::TransformException &) {
      return false;
    }
  }

  std::vector<Frontier> findFrontiers(double rx, double ry)
  {
    const auto & d = map_.data;
    const int W = map_.info.width, H = map_.info.height;
    const double res = map_.info.resolution;
    const double ox = map_.info.origin.position.x, oy = map_.info.origin.position.y;

    auto at = [&](int x, int y) -> int { return d[y * W + x]; };
    auto toWorld = [&](int x, int y, double & wx, double & wy) {
        wx = ox + (x + 0.5) * res;
        wy = oy + (y + 0.5) * res;
      };

    int sx = static_cast<int>((rx - ox) / res), sy = static_cast<int>((ry - oy) / res);
    if (sx < 0 || sx >= W || sy < 0 || sy >= H) {
      return {};
    }

    // BFS  reachable 自由格；边界格 = 自由格且 4 邻域有未知格
    std::vector<uint8_t> state(W * H, 0);   // 0=未访问 1=自由已访问 2=边界已入队
    std::queue<std::pair<int, int>> q;
    if (at(sx, sy) == 0) {
      q.emplace(sx, sy);
      state[sy * W + sx] = 1;
    }
    std::vector<std::pair<int, int>> frontier_cells;
    const int dirs[4][2] = {{1, 0}, {-1, 0}, {0, 1}, {0, -1}};
    while (!q.empty()) {
      auto [cx, cy] = q.front();
      q.pop();
      for (auto & dir : dirs) {
        int nx = cx + dir[0], ny = cy + dir[1];
        if (nx < 0 || nx >= W || ny < 0 || ny >= H) {
          continue;
        }
        int v = at(nx, ny);
        uint8_t & st = state[ny * W + nx];
        if (v == 0 && st == 0) {
          st = 1;
          q.emplace(nx, ny);
          // 检查是否贴着未知区域
          for (auto & d2 : dirs) {
            int ax = nx + d2[0], ay = ny + d2[1];
            if (ax >= 0 && ax < W && ay >= 0 && ay < H && at(ax, ay) == -1) {
              frontier_cells.emplace_back(nx, ny);
              break;
            }
          }
        } else if (v == -1 && st == 0) {
          st = 2;   // 标记未知格不再处理
        }
      }
    }

    // 边界格聚类（8 邻域 flood fill）
    std::vector<Frontier> out;
    std::vector<uint8_t> seen(W * H, 0);
    const int min_cells = get_parameter("min_frontier_cells").as_int();
    for (auto & cell : frontier_cells) {
      if (seen[cell.second * W + cell.first]) {
        continue;
      }
      std::queue<std::pair<int, int>> cq;
      cq.emplace(cell);
      seen[cell.second * W + cell.first] = 1;
      double sum_x = 0, sum_y = 0;
      int n = 0;
      while (!cq.empty()) {
        auto [cx, cy] = cq.front();
        cq.pop();
        double wx, wy;
        toWorld(cx, cy, wx, wy);
        sum_x += wx;
        sum_y += wy;
        ++n;
        for (int dx = -1; dx <= 1; ++dx) {
          for (int dy = -1; dy <= 1; ++dy) {
            int nx = cx + dx, ny = cy + dy;
            if (nx < 0 || nx >= W || ny < 0 || ny >= H || seen[ny * W + nx]) {
              continue;
            }
            // 是边界格才并入聚类
            if (at(nx, ny) != 0) {
              continue;
            }
            bool is_frontier = false;
            for (auto & d2 : dirs) {
              int ax = nx + d2[0], ay = ny + d2[1];
              if (ax >= 0 && ax < W && ay >= 0 && ay < H && at(ax, ay) == -1) {
                is_frontier = true;
                break;
              }
            }
            if (is_frontier) {
              seen[ny * W + nx] = 1;
              cq.emplace(nx, ny);
            }
          }
        }
      }
      if (n >= min_cells) {
        out.push_back({sum_x / n, sum_y / n, n});
      }
    }
    return out;
  }

  bool blacklisted(double x, double y) const
  {
    const double r = get_parameter("blacklist_radius").as_double();
    for (const auto & b : blacklist_) {
      if (std::hypot(x - b.first, y - b.second) < r) {
        return true;
      }
    }
    return false;
  }

  void sendGoal(double gx, double gy, double rx, double ry)
  {
    NavigateToPose::Goal goal;
    goal.pose.header.frame_id = get_parameter("map_frame").as_string();
    goal.pose.header.stamp = get_clock()->now();
    goal.pose.pose.position.x = gx;
    goal.pose.pose.position.y = gy;
    // 面向边界方向
    double yaw = std::atan2(gy - ry, gx - rx);
    goal.pose.pose.orientation.z = std::sin(yaw / 2.0);
    goal.pose.pose.orientation.w = std::cos(yaw / 2.0);

    RCLCPP_INFO(get_logger(), "前往边界 (%.2f, %.2f)", gx, gy);
    navigating_ = true;
    current_goal_ = {gx, gy};

    auto opts = rclcpp_action::Client<NavigateToPose>::SendGoalOptions();
    // Nav2 还没激活完时 goal 会被拒：不拉黑，下一轮重试
    opts.goal_response_callback = [this](GoalHandle::SharedPtr handle) {
        if (!handle) {
          RCLCPP_WARN(get_logger(), "目标被拒（Nav2 未就绪?），稍后重试");
          navigating_ = false;
        }
      };
    opts.result_callback = [this](const GoalHandle::WrappedResult & result) {
        navigating_ = false;
        if (result.code == rclcpp_action::ResultCode::SUCCEEDED) {
          RCLCPP_INFO(get_logger(), "到达 (%.2f, %.2f)", current_goal_.first, current_goal_.second);
        } else {
          RCLCPP_WARN(get_logger(), "目标失败(status=%d)，拉黑 (%.2f, %.2f)",
            static_cast<int>(result.code), current_goal_.first, current_goal_.second);
          blacklist_.push_back(current_goal_);
        }
      };
    nav_client_->async_send_goal(goal, opts);
  }

  void finish()
  {
    done_ = true;
    const std::string path = get_parameter("save_path").as_string();
    if (!save_client_->wait_for_service(std::chrono::seconds(5))) {
      RCLCPP_ERROR(get_logger(), "save_map 服务不可用，探索结束但未保存");
      rclcpp::shutdown();
      return;
    }
    auto req = std::make_shared<slam_toolbox::srv::SaveMap::Request>();
    req->name.data = path;
    save_client_->async_send_request(req,
      [this, path](rclcpp::Client<slam_toolbox::srv::SaveMap>::SharedFuture fut) {
        try {
          if (fut.get()->result == 0) {
            RCLCPP_INFO(get_logger(), "===== 探索完成，地图已保存到 %s.pgm / .yaml =====", path.c_str());
          } else {
            RCLCPP_ERROR(get_logger(), "保存失败: save_map 返回非零结果");
          }
        } catch (const std::exception & e) {
          RCLCPP_ERROR(get_logger(), "保存失败: %s", e.what());
        }
        rclcpp::shutdown();
      });
  }

  nav_msgs::msg::OccupancyGrid map_;
  bool have_map_ = false, navigating_ = false, done_ = false;
  int empty_rounds_ = 0;
  std::pair<double, double> current_goal_{0, 0};
  std::vector<std::pair<double, double>> blacklist_;

  rclcpp::Subscription<nav_msgs::msg::OccupancyGrid>::SharedPtr map_sub_;
  rclcpp_action::Client<NavigateToPose>::SharedPtr nav_client_;
  rclcpp::Client<slam_toolbox::srv::SaveMap>::SharedPtr save_client_;
  std::unique_ptr<tf2_ros::Buffer> tf_buffer_;
  std::shared_ptr<tf2_ros::TransformListener> tf_listener_;
  rclcpp::TimerBase::SharedPtr timer_;
};

int main(int argc, char ** argv)
{
  rclcpp::init(argc, argv);
  rclcpp::spin(std::make_shared<ExploreNode>());
  rclcpp::shutdown();
  return 0;
}
