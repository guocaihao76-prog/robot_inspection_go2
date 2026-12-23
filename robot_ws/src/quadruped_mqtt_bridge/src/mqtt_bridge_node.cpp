// 四足机器人 <-> quadruped-ops 看板 的 MQTT 桥（接口契约见 MQTT-INTERFACE.md v2.0）。
//
// 上行: 遥测 state(0.7s,retained) / 相机帧 camera(采集频率,二进制JPEG) /
//       视频流 stream_push_url 非空时 RTSP 推流(H.264) 到 MediaMTX（v2.2） /
//       设施遥测 facilities(5s,retained) / 事件 event
// 下行: cmd(assign/cancel/estop/resume) / fleet/tasks 全量快照 / alarms ack
// 任务执行: move 调用 Nav2，inspection 调用巡检 Action；完成后回写 fleet/tasks。
// 仿真没有的数据（电量/电机温度/信号）按约定发 -1。

#include <algorithm>
#include <chrono>
#include <deque>
#include <functional>
#include <iterator>
#include <optional>
#include <unordered_set>
#include <cmath>
#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <queue>
#include <random>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

#include <mosquitto.h>
#include <nlohmann/json.hpp>

#include <gst/gst.h>
#include <gst/app/gstappsrc.h>

#include "cv_bridge/cv_bridge.hpp"
#include "factory_inspection/action/inspect_point.hpp"
#include "factory_inspection/srv/get_observation.hpp"
#include "geometry_msgs/msg/twist.hpp"
#include "nav2_msgs/action/navigate_to_pose.hpp"
#include "opencv2/imgproc.hpp"
#include "opencv2/imgcodecs.hpp"
#include "rclcpp/rclcpp.hpp"
#include "rclcpp_action/rclcpp_action.hpp"
#include "sensor_msgs/msg/image.hpp"
#include "std_msgs/msg/bool.hpp"
#include "geometry_msgs/msg/pose_stamped.hpp"

using json = nlohmann::json;
using NavigateToPose = nav2_msgs::action::NavigateToPose;
using InspectPoint = factory_inspection::action::InspectPoint;
using ObservationLookup = factory_inspection::srv::GetObservation;

static int64_t nowMs()
{
  return std::chrono::duration_cast<std::chrono::milliseconds>(
    std::chrono::system_clock::now().time_since_epoch()).count();
}

static std::string base64Encode(const std::vector<int16_t> & pcm)
{
  static const char tbl[] =
    "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
  const auto * d = reinterpret_cast<const uint8_t *>(pcm.data());
  const size_t n = pcm.size() * 2;
  std::string out;
  out.reserve((n + 2) / 3 * 4);
  for (size_t i = 0; i < n; i += 3) {
    uint32_t v = static_cast<uint32_t>(d[i]) << 16 |
      (i + 1 < n ? static_cast<uint32_t>(d[i + 1]) << 8 : 0) |
      (i + 2 < n ? static_cast<uint32_t>(d[i + 2]) : 0);
    out += tbl[(v >> 18) & 63];
    out += tbl[(v >> 12) & 63];
    out += (i + 1 < n) ? tbl[(v >> 6) & 63] : '=';
    out += (i + 2 < n) ? tbl[v & 63] : '=';
  }
  return out;
}

struct Facility
{
  std::string id, name, zone;
  double base, warnAt, critAt, x, y;
  double temp;
  int lastLevel = 0;   // 0 正常 1 预警 2 严重（迟滞用）
};

struct Point
{
  std::string id, name, kind, zone, device;
  double x, y;
  double yaw = 0.0;
};

class MqttBridge : public rclcpp::Node
{
public:
  MqttBridge() : Node("mqtt_bridge"), rng_(std::random_device{}())
  {
    broker_host_ = declare_parameter("broker_host", "127.0.0.1");
    broker_port_ = declare_parameter("broker_port", 1883);
    prefix_ = declare_parameter("topic_prefix", "qbot/v1");
    robot_id_ = declare_parameter("robot_id", "QB-01");
    robot_name_ = declare_parameter("robot_name", "哨兵");
    robot_model_ = declare_parameter("robot_model", "Quadruped-Sim 四足");
    cam_quality_ = declare_parameter("cam_jpeg_quality", 90);
    // 视频推拉流（接口 v2.2）：RTSP 推到 MediaMTX；留空则只用 MQTT-JPEG 帧兜底
    stream_push_url_ = declare_parameter("stream_push_url", "");
    stream_play_url_ = declare_parameter("stream_play_url", "");
    stream_fps_ = declare_parameter("stream_fps", 10);
    stream_bitrate_ = declare_parameter("stream_bitrate", 800);
    if (!stream_push_url_.empty()) {
      gst_init(nullptr, nullptr);
    }

    // 点位表：任务 target 用点位 ID（兼容名称），坐标为仿真世界系（米）
    points_json_ = declare_parameter("points_json", R"JSON([
      {"id":"pt-boiler-1","name":"1号锅炉","x":-6.5,"y":0.0,"yaw":3.141592653589793,"deviceId":"f1","kind":"waypoint","zone":"boiler-room"},
      {"id":"pt-mill-2","name":"2号机床","x":6.8,"y":-0.5,"kind":"waypoint","zone":"mill-area"},
      {"id":"pt-dry-1","name":"1号烘干塔","x":-0.5,"y":-3.8,"kind":"waypoint","zone":"drying"},
      {"id":"pt-air-1","name":"空压机站","x":5.2,"y":3.8,"kind":"waypoint"},
      {"id":"pt-shelf-n","name":"货架区-北排","x":0.0,"y":1.3,"kind":"waypoint","zone":"shelf-north"},
      {"id":"pt-shelf-s","name":"货架区-南排","x":0.0,"y":-1.2,"kind":"waypoint","zone":"shelf-south"},
      {"id":"charger-1","name":"充电区-1号桩","x":8.0,"y":5.0,"kind":"charger","zone":"charging"}
    ])JSON");
    zones_json_ = declare_parameter("zones_json", R"JSON([
      {"id":"boiler-room","name":"锅炉房","x":-10,"y":-2,"width":3.5,"height":4},
      {"id":"mill-area","name":"机加工区","x":6.5,"y":-2,"width":3.5,"height":3},
      {"id":"shelf-north","name":"仓库货架区","x":-5.5,"y":1,"width":11,"height":2.5},
      {"id":"shelf-south","name":"货架区南","x":-4.5,"y":-3.5,"width":9,"height":2},
      {"id":"charging","name":"充电区","x":6.5,"y":3.5,"width":3,"height":3},
      {"id":"drying","name":"烘干区","x":-2,"y":-6.5,"width":3,"height":3}
    ])JSON");
    // site/map 用左上角原点坐标系：x' = x + offset，y' = y + offset
    map_offset_x_ = declare_parameter("map_offset_x", 10.0);
    map_offset_y_ = declare_parameter("map_offset_y", 7.0);
    map_width_ = declare_parameter("map_width", 20.0);
    map_height_ = declare_parameter("map_height", 14.0);

    // 语音链路（VOICE-INTERFACE.md）：麦克风上行 + piper TTS 下行
    voice_enabled_ = declare_parameter("voice_enabled", true);
    mic_device_ = declare_parameter("mic_device", "");
    vad_threshold_ = declare_parameter("vad_threshold", 300.0);
    rec_max_s_ = declare_parameter("rec_max_seconds", 8.0);
    piper_bin_ = declare_parameter(
      "piper_bin", "/home/chen/venvs/piper/bin/piper");
    piper_model_ = declare_parameter(
      "piper_model", "/home/chen/Documents/class9/models/piper/zh_CN-huayan-medium.onnx");
    save_recordings_ = declare_parameter("save_recordings", true);
    recordings_dir_ = declare_parameter(
      "recordings_dir", "/home/chen/Documents/class9/recordings");
    facilities_json_ = declare_parameter("facilities_json", R"JSON([
      {"id":"f1","name":"1号锅炉","zone":"锅炉房","base":86,"warnAt":92,"critAt":100,"x":-8.0,"y":0.0},
      {"id":"f2","name":"2号机床","zone":"机加工区","base":45,"warnAt":60,"critAt":75,"x":8.0,"y":-0.5},
      {"id":"f3","name":"1号烘干塔","zone":"烘干区","base":60,"warnAt":70,"critAt":80,"x":-0.5,"y":-5.0},
      {"id":"f4","name":"空压机站","zone":"动力区","base":40,"warnAt":55,"critAt":65,"x":6.0,"y":4.5}
    ])JSON");

    start_ms_ = nowMs();
    try {
      for (auto & p : json::parse(points_json_)) {
        Point pt;
        pt.id = p["id"]; pt.name = p["name"];
        pt.x = p["x"]; pt.y = p["y"];
        pt.kind = p.value("kind", "waypoint");
        pt.zone = p.value("zone", "");
        pt.device = p.value("deviceId", "");
        pt.yaw = p.value("yaw", 0.0);
        points_.push_back(pt);
      }
      for (auto & f : json::parse(facilities_json_)) {
        Facility fac;
        fac.id = f["id"]; fac.name = f["name"]; fac.zone = f["zone"];
        fac.base = f["base"]; fac.warnAt = f["warnAt"]; fac.critAt = f["critAt"];
        fac.x = f["x"]; fac.y = f["y"];
        fac.temp = fac.base;
        facilities_.push_back(fac);
      }
    } catch (const std::exception & e) {
      RCLCPP_ERROR(get_logger(), "点位表/设施 JSON 解析失败: %s", e.what());
    }

    // ROS 侧
    pose_sub_ = create_subscription<geometry_msgs::msg::PoseStamped>(
      "/model/quadruped/pose", 10, [this](geometry_msgs::msg::PoseStamped::SharedPtr m) { onPose(m); });
    img_sub_ = create_subscription<sensor_msgs::msg::Image>(
      "/depth_camera/image", 2, [this](sensor_msgs::msg::Image::SharedPtr m) { onImage(m); });
    // estop 信号（transient_local：晚启动的 cmd_vel_filter 也能拿到锁存状态）
    rclcpp::QoS estop_qos(1);
    estop_qos.transient_local();
    estop_pub_ = create_publisher<std_msgs::msg::Bool>("/estop_soft", estop_qos);
    nav_client_ = rclcpp_action::create_client<NavigateToPose>(this, "navigate_to_pose");
    inspection_client_ = rclcpp_action::create_client<InspectPoint>(this, "inspect_point");
    observation_client_ = create_client<ObservationLookup>("get_observation");
    command_timer_ = create_wall_timer(std::chrono::milliseconds(50), [this] { drainCommands(); });

    telemetry_timer_ = create_wall_timer(
      std::chrono::milliseconds(700), [this] { publishState(); });
    facility_timer_ = create_wall_timer(
      std::chrono::seconds(5), [this] { publishFacilities(); });
    site_map_timer_ = create_wall_timer(
      std::chrono::seconds(30), [this] { publishSiteMap(); });

    if (voice_enabled_) {
      ptt_sub_ = create_subscription<std_msgs::msg::Bool>(
        "/voice/ptt", 10,
        [this](std_msgs::msg::Bool::SharedPtr m) { onPtt(m); });
      tts_thread_ = std::thread([this] { ttsWorker(); });
      RCLCPP_INFO(get_logger(), "语音链路已开启: /voice/ptt 触发录音, piper 播报");
    }

    mqttInit();
    RCLCPP_INFO(get_logger(), "MQTT 桥启动: %s:%d 前缀 %s 机器人 %s",
      broker_host_.c_str(), broker_port_, prefix_.c_str(), robot_id_.c_str());
  }

  ~MqttBridge() override
  {
    if (gst_pipeline_) {
      gst_element_set_state(gst_pipeline_, GST_STATE_NULL);
      gst_object_unref(gst_pipeline_);
    }
    if (tts_thread_.joinable()) {
      tts_cv_.notify_all();
      tts_thread_.join();
    }
    if (mosq_) {
      mosquitto_disconnect(mosq_);
      mosquitto_loop_stop(mosq_, true);
      mosquitto_destroy(mosq_);
    }
    mosquitto_lib_cleanup();
  }

private:
  // ================= MQTT =================
  void mqttInit()
  {
    mosquitto_lib_init();
    mosq_ = mosquitto_new(robot_id_.c_str(), true, this);

    // LWT：掉线时看板显示故障
    json lwt = {{"robotId", robot_id_}, {"status", "fault"}, {"ts", nowMs()}};
    std::string lwtStr = lwt.dump();
    std::string stateTopic = prefix_ + "/robots/" + robot_id_ + "/state";
    mosquitto_will_set(mosq_, stateTopic.c_str(), lwtStr.size(), lwtStr.data(), 1, true);

    mosquitto_connect_callback_set(mosq_, &MqttBridge::onConnect);
    mosquitto_message_callback_set(mosq_, &MqttBridge::onMessage);
    int rc = mosquitto_connect_async(mosq_, broker_host_.c_str(), broker_port_, 30);
    if (rc != MOSQ_ERR_SUCCESS) {
      RCLCPP_ERROR(get_logger(), "MQTT connect 失败: %s", mosquitto_strerror(rc));
    }
    mosquitto_loop_start(mosq_);
  }

  static void onConnect(mosquitto * m, void * obj, int rc)
  {
    auto * self = static_cast<MqttBridge *>(obj);
    if (rc != 0) {
      RCLCPP_WARN(self->get_logger(), "MQTT 连接返回码 %d，自动重连中", rc);
      return;
    }
    RCLCPP_INFO(self->get_logger(), "MQTT 已连接");
    self->connected_ = true;
    std::string p = self->prefix_;
    mosquitto_subscribe(m, nullptr, (p + "/robots/" + self->robot_id_ + "/cmd").c_str(), 1);
    mosquitto_subscribe(m, nullptr, (p + "/robots/" + self->robot_id_ + "/tts").c_str(), 1);
    mosquitto_subscribe(m, nullptr, (p + "/fleet/tasks").c_str(), 1);
    mosquitto_subscribe(m, nullptr, (p + "/alarms/+/ack").c_str(), 1);
    self->publishState();   // 连接后立刻补一条 retained 遥测，顶掉 LWT
    self->publishSiteMap();
  }

  static void onMessage(mosquitto *, void * obj, const mosquitto_message * msg)
  {
    auto * self = static_cast<MqttBridge *>(obj);
    if (!msg->payload || msg->payloadlen <= 0) return;
    std::string topic(msg->topic);
    std::string payload(static_cast<char *>(msg->payload), msg->payloadlen);
    try {
      if (topic == self->prefix_ + "/robots/" + self->robot_id_ + "/cmd") {
        if (!msg->retain) self->enqueueCommand(payload);
      } else if (topic == self->prefix_ + "/fleet/tasks") {
        auto snapshot = json::parse(payload);
        if (!snapshot.is_array()) return;
        std::lock_guard<std::mutex> lk(self->tasks_mutex_);
        self->tasks_ = std::move(snapshot);
      } else if (topic.find("/alarms/") != std::string::npos) {
        RCLCPP_INFO(self->get_logger(), "告警确认: %s", payload.c_str());
      } else if (topic == self->prefix_ + "/robots/" + self->robot_id_ + "/tts") {
        self->enqueueTts(json::parse(payload).value("text", ""));
      }
    } catch (const std::exception & e) {
      RCLCPP_WARN(self->get_logger(), "MQTT 消息解析失败 %s: %s", topic.c_str(), e.what());
    }
  }

  void mqttPub(const std::string & topic, const std::string & payload, int qos, bool retain)
  {
    if (mosq_) {
      mosquitto_publish(mosq_, nullptr, topic.c_str(), payload.size(), payload.data(), qos, retain);
    }
  }
  void mqttPubBin(const std::string & topic, const std::vector<uint8_t> & data)
  {
    if (mosq_) {
      mosquitto_publish(mosq_, nullptr, topic.c_str(), data.size(), data.data(), 0, false);
    }
  }

  // ================= 厂区地图（site/map，retained） =================
  void publishSiteMap()
  {
    if (!connected_) {
      return;
    }
    json zones = json::array();
    for (const auto & z : json::parse(zones_json_)) {
      zones.push_back({
        {"id", z["id"]}, {"name", z["name"]},
        {"x", z["x"].get<double>() + map_offset_x_},
        {"y", z["y"].get<double>() + map_offset_y_},
        {"width", z["width"]}, {"height", z["height"]}});
    }
    json pts = json::array();
    for (const auto & p : points_) {
      json pt = {
        {"id", p.id}, {"name", p.name},
        {"x", p.x + map_offset_x_}, {"y", p.y + map_offset_y_},
        {"kind", p.kind}};
      if (!p.zone.empty()) {
        pt["zone"] = p.zone;
      }
      pts.push_back(pt);
    }
    json j = {{"version", 1}, {"width", map_width_}, {"height", map_height_},
      {"zones", zones}, {"points", pts}, {"updatedAt", nowMs()}};
    mqttPub(prefix_ + "/site/map", j.dump(), 1, true);
  }

  // ================= 遥测 =================
  void onPose(const geometry_msgs::msg::PoseStamped::SharedPtr & m)
  {
    double t = m->header.stamp.sec + m->header.stamp.nanosec * 1e-9;
    double x = m->pose.position.x, y = m->pose.position.y;
    const auto & q = m->pose.orientation;
    double yaw = std::atan2(2.0 * (q.w * q.z + q.x * q.y), 1.0 - 2.0 * (q.y * q.y + q.z * q.z));
    std::lock_guard<std::mutex> lk(pose_mutex_);
    if (have_pose_) {
      double dt = t - last_t_;
      if (dt > 1e-3) {
        double v = std::hypot(x - last_x_, y - last_y_) / dt;
        speed_ = 0.7 * speed_ + 0.3 * v;   // 低通
      }
    }
    last_t_ = t; last_x_ = x; last_y_ = y;
    heading_ = yaw;
    have_pose_ = true;
  }

  void publishState()
  {
    if (!mosq_) {
      return;
    }
    std::string status;
    double x = 0, y = 0, heading = 0, speed = 0;
    {
      std::lock_guard<std::mutex> lk(pose_mutex_);
      x = last_x_; y = last_y_; heading = heading_; speed = speed_;
    }
    if (estop_) {
      status = "fault";
    } else if (charging_) {
      status = "charging";
    } else if (nav_active_ || speed > 0.05) {
      status = "working";
    } else {
      status = "idle";
    }
    updateSimulatedSensors(x, y, speed, status);
    json j = {
      {"robotId", robot_id_}, {"name", robot_name_}, {"model", robot_model_},
      {"ts", nowMs()}, {"status", status},
      {"battery", battery_},
      {"x", x + map_offset_x_}, {"y", y + map_offset_y_}, {"speed", speed}, {"heading", heading},
      {"motorTemp", motor_temp_}, {"signal", signal_},
      {"uptimeH", (nowMs() - start_ms_) / 3600000.0},
      {"currentTask", current_task_title_.empty() ? json(nullptr) : json(current_task_title_)},
      {"cam", 0},
    };
    if (!inspection_stage_.empty()) j["inspectionStage"] = inspection_stage_;
    if (!stream_play_url_.empty()) {
      j["stream"] = stream_play_url_;   // v2.2：看板优先拉流，MQTT 帧兜底
    }
    mqttPub(prefix_ + "/robots/" + robot_id_ + "/state", j.dump(), 1, true);
  }

  // ================= 相机 =================
  void onImage(const sensor_msgs::msg::Image::SharedPtr & m)
  {
    if (!mosq_) {
      return;
    }
    try {
      cv::Mat img = cv_bridge::toCvCopy(m, "bgr8")->image;
      // OSD：时间 + 坐标（电量无数据不烧录）
      double x, y;
      {
        std::lock_guard<std::mutex> lk(pose_mutex_);
        x = last_x_; y = last_y_;
      }
      char osd[128];
      std::time_t tt = std::time(nullptr);
      std::tm tm;
      localtime_r(&tt, &tm);
      std::snprintf(osd, sizeof(osd), "%02d:%02d:%02d  x:%.1f y:%.1f",
        tm.tm_hour, tm.tm_min, tm.tm_sec, x, y);
      // OSD 字号随分辨率缩放（以 320 宽为基准等比放大）
      const double sc = img.cols / 320.0;
      cv::putText(img, osd, {(int)(6 * sc), img.rows - (int)(8 * sc)},
        cv::FONT_HERSHEY_SIMPLEX, 0.55 * sc, {0, 255, 0},
        std::max(1, (int)(2 * sc)), cv::LINE_8);
      // 有推流时 MQTT 帧降为 2fps 兜底预览（接口文档建议 0.5~2fps），无推流时全帧率
      const int64_t nowms = nowMs();
      const int mqtt_fps = stream_push_url_.empty() ? 10 : 2;
      if (nowms - last_mqtt_frame_ms_ >= 1000 / mqtt_fps) {
        last_mqtt_frame_ms_ = nowms;
        std::vector<uint8_t> jpg;
        std::vector<int> params = {cv::IMWRITE_JPEG_QUALITY, cam_quality_};
        cv::imencode(".jpg", img, jpg, params);
        mqttPubBin(prefix_ + "/robots/" + robot_id_ + "/camera", jpg);
      }
      if (!stream_push_url_.empty()) {
        pushStreamFrame(img);
      }
    } catch (const std::exception & e) {
      RCLCPP_WARN_THROTTLE(get_logger(), *get_clock(), 10000, "相机帧处理失败: %s", e.what());
    }
  }

  // ================= 视频推流（RTSP -> MediaMTX，接口 v2.2） =================
  void pushStreamFrame(const cv::Mat & img)
  {
    const int64_t now = nowMs();
    if (now - last_stream_ms_ < 1000 / stream_fps_) {
      return;
    }
    last_stream_ms_ = now;

    if (!gst_pipeline_) {   // 首帧才建管线（此时才知道分辨率）
      std::string desc =
        "appsrc name=src is-live=true format=time ! "
        "video/x-raw,format=BGR,width=" + std::to_string(img.cols) +
        ",height=" + std::to_string(img.rows) +
        ",framerate=" + std::to_string(stream_fps_) + "/1 ! "
        "videoconvert ! video/x-raw,format=I420 ! "
        "x264enc tune=zerolatency speed-preset=veryfast bitrate=" +
        std::to_string(stream_bitrate_) + " key-int-max=10 ! "
        "h264parse config-interval=1 ! "
        "rtspclientsink location=" + stream_push_url_ + " protocols=tcp latency=0";
      GError * err = nullptr;
      gst_pipeline_ = gst_parse_launch(desc.c_str(), &err);
      if (!gst_pipeline_) {
        RCLCPP_ERROR(get_logger(), "推流管线创建失败: %s", err ? err->message : "?");
        stream_push_url_.clear();   // 配置错误，不再重试
        return;
      }
      gst_appsrc_ = gst_bin_get_by_name(GST_BIN(gst_pipeline_), "src");
      gst_bus_ = gst_element_get_bus(gst_pipeline_);
      gst_element_set_state(gst_pipeline_, GST_STATE_PLAYING);
      stream_t0_ms_ = now;   // PTS 墙钟零点
      RCLCPP_INFO(get_logger(), "RTSP 推流启动: %s (%dx%d@%dfps %dkbps)",
        stream_push_url_.c_str(), img.cols, img.rows, stream_fps_, stream_bitrate_);
    }

    if (gst_bus_) {   // 非阻塞收错误：MediaMTX 掉线时拆管线，下一帧重建（自动重连）
      GstMessage * msg = gst_bus_timed_pop_filtered(gst_bus_, 0, GST_MESSAGE_ERROR);
      if (msg) {
        GError * e = nullptr;
        gst_message_parse_error(msg, &e, nullptr);
        RCLCPP_WARN_THROTTLE(get_logger(), *get_clock(), 10000,
          "推流错误: %s（MediaMTX 在线吗？）", e->message);
        gst_message_unref(msg);
        gst_element_set_state(gst_pipeline_, GST_STATE_NULL);
        gst_object_unref(gst_pipeline_);
        gst_object_unref(gst_appsrc_);
        gst_object_unref(gst_bus_);
        gst_pipeline_ = nullptr; gst_appsrc_ = nullptr; gst_bus_ = nullptr;
        return;
      }
    }

    GstBuffer * buf = gst_buffer_new_allocate(nullptr, img.total() * img.elemSize(), nullptr);
    GstMapInfo map;
    gst_buffer_map(buf, &map, GST_MAP_WRITE);
    std::memcpy(map.data, img.data, map.size);
    gst_buffer_unmap(buf, &map);
    // PTS 用真实墙钟（相对首帧），不用帧号推算——仿真出帧慢且不均匀时，
    // 流时间轴仍与真实时间一致，看板端不会"快放/跳帧"，关键帧间隔也不被拉长
    GST_BUFFER_PTS(buf) = (now - stream_t0_ms_) * GST_MSECOND;
    GST_BUFFER_DURATION(buf) = GST_SECOND / stream_fps_;
    GstFlowReturn ret = gst_app_src_push_buffer(GST_APP_SRC(gst_appsrc_), buf);
    if (ret != GST_FLOW_OK) {
      RCLCPP_WARN_THROTTLE(get_logger(), *get_clock(), 10000, "推流 push 返回 %d", (int)ret);
    }
  }

  // ================= 指令与任务 =================
  // Mosquitto receives on its own thread. The ROS executor owns task state.
  void enqueueCommand(const std::string & payload)
  {
    const json command = json::parse(payload);
    const auto action = command.value("action", "");
    const bool control = action == "estop" || action == "cancel" || action == "resume";
    std::lock_guard<std::mutex> lock(command_mutex_);
    if (!control && commands_.size() >= 48) {
      RCLCPP_WARN(get_logger(), "MQTT command queue busy");
      return;
    }
    if (commands_.size() >= 64) {
      const auto ordinary = std::find_if(commands_.begin(), commands_.end(), [](const json & queued) {
        const auto type = queued.value("action", "");
        return type != "estop" && type != "cancel" && type != "resume";
      });
      if (ordinary == commands_.end()) {
        if (action != "estop") {
          RCLCPP_WARN(get_logger(), "MQTT control queue busy");
          return;
        }
        commands_.pop_front();
      } else {
        commands_.erase(ordinary);
      }
    }
    commands_.push_back(command);
  }

  void drainCommands()
  {
    std::deque<json> ready;
    {
      std::lock_guard<std::mutex> lock(command_mutex_);
      ready.swap(commands_);
    }
    for (const auto & command : ready) {
      try {
        handleCmd(command);
      } catch (const std::exception & error) {
        RCLCPP_WARN(get_logger(), "Invalid MQTT command: %s", error.what());
      }
    }
    if (lookup_pending_ && std::chrono::steady_clock::now() >= lookup_deadline_) {
      observation_client_->remove_pending_request(*lookup_pending_);
      publishObservationReply(lookup_cmd_id_, lookup_window_id_, "timeout");
      lookup_pending_.reset();
    }
  }

  bool rememberCommand(const std::string & id)
  {
    if (id.empty()) return true;
    if (!seen_commands_.insert(id).second) return false;
    recent_commands_.push_back(id);
    if (recent_commands_.size() > 512) {
      seen_commands_.erase(recent_commands_.front());
      recent_commands_.pop_front();
    }
    return true;
  }

  void handleCmd(const json & cmd)
  {
    const auto action = cmd.value("action", "");
    if (action == "lookup_observation") {
      lookupObservation(cmd);
      return;
    }
    auto dedup_id = cmd.value("cmdId", "");
    if (dedup_id.empty() && action == "assign" && cmd.contains("task") &&
      cmd["task"].is_object() && cmd["task"].contains("id"))
    {
      dedup_id = "legacy-assign:" + cmd["task"]["id"].dump();
    }
    if (!rememberCommand(dedup_id)) return;

    if (action == "estop" || action == "resume") {
      estop_ = action == "estop";
      if (estop_) cancelActive();
      std_msgs::msg::Bool stop;
      stop.data = estop_;
      estop_pub_->publish(stop);
      publishEvent(estop_ ? "critical" : "info", robot_id_, estop_ ? "急停触发" : "急停解除");
      publishState();
    } else if (action == "cancel") {
      if (cmd.contains("task") && cmd["task"].is_object() &&
        cmd["task"].contains("id") && cmd["task"].value("id", -1) != current_task_id_)
      {
        return;
      }
      cancelActive();
    } else if (action == "assign" && cmd.contains("task") && cmd["task"].is_object()) {
      if (estop_ || nav_active_) {
        publishEvent("warning", robot_id_, estop_ ? "急停状态，拒绝任务指派" : "已有任务正在执行或取消");
        return;
      }
      assignTask(cmd["task"]);
    }
  }

  void assignTask(const json & task)
  {
    const auto target = task.value("target", "");
    const auto title = task.value("title", "");
    const auto type = task.value("type", "move");
    const int id = task.value("id", -1);
    const auto point = std::find_if(points_.begin(), points_.end(), [&](const Point & item) {
      return item.id == target || item.name == target;
    });
    if (id < 0 || target.empty() || point == points_.end()) {
      publishEvent("warning", robot_id_, "任务 ID 或测点无效");
      return;
    }
    const bool inspection = type == "inspection";
    if (inspection && point->device.empty()) {
      publishEvent("warning", robot_id_, "该测点未配置巡检回放: " + target);
      return;
    }
    if (!(inspection ? inspection_client_->action_server_is_ready() : nav_client_->action_server_is_ready())) {
      publishEvent("warning", robot_id_, "任务服务尚未就绪: " + title);
      return;
    }

    geometry_msgs::msg::PoseStamped pose;
    pose.header.frame_id = "map";
    pose.pose.position.x = point->x;
    pose.pose.position.y = point->y;
    pose.pose.orientation.z = std::sin(point->yaw / 2.0);
    pose.pose.orientation.w = std::cos(point->yaw / 2.0);
    const uint64_t execution = ++execution_;
    nav_active_ = true;
    current_task_id_ = id;
    current_task_title_ = title;
    inspection_stage_ = inspection ? "queued" : "";
    publishState();
    try {
      if (inspection) {
        InspectPoint::Goal goal;
        goal.task_id = std::to_string(id);
        goal.point_id = point->id;
        goal.device_id = point->device;
        goal.pose = pose;
        using Handle = rclcpp_action::ClientGoalHandle<InspectPoint>;
        rclcpp_action::Client<InspectPoint>::SendGoalOptions options;
        options.feedback_callback =
          [this, execution](Handle::SharedPtr, const std::shared_ptr<const InspectPoint::Feedback> feedback) {
            if (execution != execution_ || !nav_active_ || cancel_requested_) return;
            inspection_stage_ = feedback->stage;
            publishState();
          };
        dispatchGoal<InspectPoint>(inspection_client_, goal, execution, options,
          [this, id](const Handle::WrappedResult & result) {
            if (result.code == rclcpp_action::ResultCode::SUCCEEDED && result.result &&
              !result.result->window_id.empty())
            {
              const auto record = json::parse(result.result->observation_json, nullptr, false);
              if (record.is_object() && record.value("windowId", "") == result.result->window_id &&
                completeTask(id, record))
              {
                mqttPub(prefix_ + "/robots/" + robot_id_ + "/inspection/result", record.dump(), 1, false);
                return;
              }
            }
            const auto detail = result.result ? result.result->detail : "no_result";
            publishEvent("warning", robot_id_, "巡检未完成: " + current_task_title_ + " " + detail);
          });
      } else {
        NavigateToPose::Goal goal;
        goal.pose = pose;
        using Handle = rclcpp_action::ClientGoalHandle<NavigateToPose>;
        dispatchGoal<NavigateToPose>(nav_client_, goal, execution, {},
          [this, id](const Handle::WrappedResult & result) {
            if (result.code == rclcpp_action::ResultCode::SUCCEEDED) completeTask(id, json());
            else publishEvent("warning", robot_id_, "导航未完成: " + current_task_title_);
          });
      }
    } catch (...) {
      resetActive();
      throw;
    }
  }

  template<class Action, class OnResult>
  void dispatchGoal(
    typename rclcpp_action::Client<Action>::SharedPtr client,
    const typename Action::Goal & goal, uint64_t execution,
    typename rclcpp_action::Client<Action>::SendGoalOptions options, OnResult onResult)
  {
    using Handle = rclcpp_action::ClientGoalHandle<Action>;
    options.goal_response_callback = [this, execution, client](typename Handle::SharedPtr handle) {
        if (execution != execution_ || !nav_active_) {
          if (handle) {
            try {
              client->async_cancel_goal(handle);
            } catch (const std::exception & error) {
              RCLCPP_WARN(get_logger(), "Late goal cancellation: %s", error.what());
            }
          }
          return;
        }
        if (!handle) {
          if (!cancel_requested_) publishEvent("warning", robot_id_, "任务被拒绝");
          resetActive();
          return;
        }
        cancel_goal_ = [client, handle] { client->async_cancel_goal(handle); };
        if (cancel_requested_) requestGoalCancellation();
      };
    options.result_callback = [this, execution, onResult](const typename Handle::WrappedResult & result) {
        if (execution != execution_ || !nav_active_) return;
        try {
          if (!cancel_requested_) onResult(result);
        } catch (const std::exception & error) {
          RCLCPP_ERROR(get_logger(), "Task result handling failed: %s", error.what());
        }
        resetActive();
      };
    client->async_send_goal(goal, options);
  }

  void cancelActive()
  {
    if (!nav_active_ || cancel_requested_) return;
    cancel_requested_ = true;
    if (!inspection_stage_.empty()) inspection_stage_ = "canceling";
    requestGoalCancellation();
    publishState();
  }

  void requestGoalCancellation()
  {
    if (!cancel_goal_) return;
    try {
      cancel_goal_();
    } catch (const std::exception & error) {
      RCLCPP_WARN(get_logger(), "Task cancellation failed: %s", error.what());
    }
  }

  void resetActive()
  {
    nav_active_ = false;
    cancel_requested_ = false;
    cancel_goal_ = {};
    current_task_id_ = -1;
    current_task_title_.clear();
    inspection_stage_.clear();
    publishState();
  }

  bool completeTask(int id, const json & observation)
  {
    json snapshot;
    {
      std::lock_guard<std::mutex> lock(tasks_mutex_);
      auto entry = std::find_if(tasks_.begin(), tasks_.end(), [id](const json & task) {
        return task.is_object() && task.value("id", -2) == id;
      });
      if (entry == tasks_.end()) {
        tasks_.push_back({{"id", id}, {"title", current_task_title_}, {"robotId", robot_id_}});
        entry = std::prev(tasks_.end());
      } else if (entry->value("status", "") == "revoked") {
        return false;
      }
      (*entry)["status"] = "completed";
      (*entry)["updatedAt"] = nowMs();
      if (observation.is_object()) {
        (*entry)["observationWindowId"] = observation.at("windowId");
      }
      snapshot = tasks_;
    }
    mqttPub(prefix_ + "/fleet/tasks", snapshot.dump(), 1, true);
    return true;
  }

  void publishObservationReply(const std::string & commandId, const std::string & windowId,
    const std::string & status, const json & record = json())
  {
    const json message = {{"cmdId", commandId}, {"windowId", windowId},
      {"status", status}, {"observation", record}};
    mqttPub(prefix_ + "/robots/" + robot_id_ + "/inspection/lookup", message.dump(), 1, false);
  }

  void lookupObservation(const json & cmd)
  {
    const auto command = cmd.value("cmdId", "");
    const auto window = cmd.value("windowId", "");
    if (command.empty() || window.size() != 32 || window.find_first_not_of("0123456789abcdef") != std::string::npos) {
      publishObservationReply(command, window, "invalid_request");
      return;
    }
    if (lookup_pending_ || !observation_client_->service_is_ready()) {
      publishObservationReply(command, window, lookup_pending_ ? "busy" : "unavailable");
      return;
    }
    auto request = std::make_shared<ObservationLookup::Request>();
    request->window_id = window;
    auto pending = observation_client_->async_send_request(request,
      [this, command, window](rclcpp::Client<ObservationLookup>::SharedFuture future) {
        lookup_pending_.reset();
        const auto response = future.get();
        auto record = json::parse(response->observation_json, nullptr, false);
        publishObservationReply(command, window, response->status, record.is_object() ? record : json());
      });
    lookup_pending_ = pending.request_id;
    lookup_cmd_id_ = command;
    lookup_window_id_ = window;
    lookup_deadline_ = std::chrono::steady_clock::now() + std::chrono::seconds(3);
  }


  // ================= 设施（模拟） =================
  void publishFacilities()
  {
    if (!mosq_) {
      return;
    }
    std::normal_distribution<double> noise(0.0, 0.3);
    double t = (nowMs() - start_ms_) / 1000.0;
    for (auto & f : facilities_) {
      // 基准 + 慢周期波动 + 噪声，偶发漂移制造告警
      double drift = 4.0 * std::sin(t / 120.0 + f.base);
      f.temp = 0.98 * f.temp + 0.02 * (f.base + drift) + noise(rng_);
      json j = {{"facilityId", f.id}, {"name", f.name}, {"zone", f.zone},
        {"base", f.base}, {"warnAt", f.warnAt}, {"critAt", f.critAt},
        {"temp", f.temp}, {"x", f.x + map_offset_x_}, {"y", f.y + map_offset_y_}, {"ts", nowMs()}};
      mqttPub(prefix_ + "/facilities/" + f.id + "/state", j.dump(), 1, true);

      int level = f.temp >= f.critAt ? 2 : (f.temp >= f.warnAt ? 1 : 0);
      if (level > f.lastLevel) {
        publishEvent(level == 2 ? "critical" : "warning", f.name,
          "温度 " + std::to_string(f.temp).substr(0, 5) + "°C 越过" +
            (level == 2 ? "临界" : "预警") + "阈值");
      }
      f.lastLevel = level;
    }
  }

  // ================= 仿真传感器值（电量/电机温度/信号） =================
  void updateSimulatedSensors(double x, double y, double speed, const std::string & status)
  {
    const int64_t now = nowMs();
    if (last_sim_ms_ == 0) {
      last_sim_ms_ = now;
      return;
    }
    const double dt = std::min(5.0, std::max(0.0, (now - last_sim_ms_) / 1000.0));
    last_sim_ms_ = now;
    std::normal_distribution<double> noise(0.0, 0.15);

    // 电量：放电与充电桩（8,5）附近 1m 内静止自动充电
    const double charge_x = 8.0, charge_y = 5.0;
    const bool near_charger = std::hypot(x - charge_x, y - charge_y) < 1.0;
    if (near_charger && speed < 0.02 && battery_ < 99.5) {
      charging_ = true;
      battery_ = std::min(100.0, battery_ + 0.15 * dt);
      low_batt_warned_ = false;
    } else {
      charging_ = false;
      // working ~29%/h，idle ~7%/h
      battery_ = std::max(0.0, battery_ - (status == "working" ? 0.008 : 0.002) * dt);
    }
    if (battery_ < 20.0 && !low_batt_warned_) {
      low_batt_warned_ = true;
      publishEvent("warning", robot_id_, "电量低于 20%");
    }

    // 电机温度：一阶惯性向"环境温度+速度负载"靠拢 + 噪声
    const double target_temp = 30.0 + 20.0 * speed;
    motor_temp_ += 0.03 * dt * (target_temp - motor_temp_) + noise(rng_);

    // 信号强度：-45~-65 dBm 随机游走
    signal_ = std::max(-65.0, std::min(-45.0, signal_ + noise(rng_)));
  }

  void publishEvent(const std::string & level, const std::string & source, const std::string & message)
  {
    json j = {{"alarmId", ++alarm_id_}, {"ts", nowMs()}, {"level", level},
      {"source", source}, {"message", message}};
    mqttPub(prefix_ + "/event", j.dump(), 1, false);
    RCLCPP_INFO(get_logger(), "事件[%s] %s: %s", level.c_str(), source.c_str(), message.c_str());
  }

  // ================= 语音上行：按键说话 -> robots/{id}/audio =================
  void onPtt(const std_msgs::msg::Bool::SharedPtr & m)
  {
    if (m->data) {
      if (!recording_.exchange(true)) {
        stop_requested_ = false;
        std::thread([this] { recordAndPublish(); }).detach();
      }
    } else if (recording_) {
      stop_requested_ = true;   // 手动结束录音
    }
  }

  static void writeWav(const std::string & path, const std::vector<int16_t> & pcm, int rate)
  {
    std::ofstream f(path, std::ios::binary);
    int32_t dataSize = static_cast<int32_t>(pcm.size() * 2);
    int32_t fileSize = 36 + dataSize;
    int32_t fmtSize = 16, rate32 = rate, byteRate = rate * 2;
    int16_t audioFmt = 1, channels = 1, blockAlign = 2, bits = 16;
    f.write("RIFF", 4);
    f.write(reinterpret_cast<char *>(&fileSize), 4);
    f.write("WAVE", 4);
    f.write("fmt ", 4);
    f.write(reinterpret_cast<char *>(&fmtSize), 4);
    f.write(reinterpret_cast<char *>(&audioFmt), 2);
    f.write(reinterpret_cast<char *>(&channels), 2);
    f.write(reinterpret_cast<char *>(&rate32), 4);
    f.write(reinterpret_cast<char *>(&byteRate), 4);
    f.write(reinterpret_cast<char *>(&blockAlign), 2);
    f.write(reinterpret_cast<char *>(&bits), 2);
    f.write("data", 4);
    f.write(reinterpret_cast<char *>(&dataSize), 4);
    f.write(reinterpret_cast<const char *>(pcm.data()), dataSize);
  }

  void recordAndPublish()
  {
    // arecord 常驻采集，静音断句后 fclose 管道（SIGPIPE 终止子进程）
    const std::string dev = mic_device_.empty() ? "" : (" -D " + mic_device_);
    const std::string cmd =
      "arecord -q -f S16_LE -r 16000 -c 1" + dev + " 2>/dev/null";
    FILE * pipe = popen(cmd.c_str(), "r");
    if (!pipe) {
      RCLCPP_ERROR(get_logger(), "arecord 启动失败");
      recording_ = false;
      return;
    }
    std::vector<int16_t> pcm;
    bool speech = false;
    const auto t0 = std::chrono::steady_clock::now();
    constexpr int kChunk = 1600;   // 100ms @16kHz
    // 结束条件：手动停止（再按回车）/ 达到最长时间 / 一直无声满 3 秒
    while (true) {
      int16_t buf[kChunk];
      const size_t n = fread(buf, sizeof(int16_t), kChunk, pipe);
      const auto now = std::chrono::steady_clock::now();
      const double elapsed = std::chrono::duration<double>(now - t0).count();
      if (n == 0 || elapsed > rec_max_s_ || stop_requested_) {
        break;
      }
      pcm.insert(pcm.end(), buf, buf + n);
      double acc = 0.0;
      for (size_t i = 0; i < n; ++i) {
        acc += static_cast<double>(buf[i]) * buf[i];
      }
      if (std::sqrt(acc / std::max<size_t>(n, 1)) > vad_threshold_) {
        speech = true;
      }
      if (!speech && elapsed > 3.0) {
        break;   // 3 秒没声音，发静默让网关回复"没听清"
      }
    }
    fclose(pipe);   // arecord 收到 SIGPIPE 退出
    recording_ = false;

    const double dur = static_cast<double>(pcm.size()) / 16000.0;
    RCLCPP_INFO(get_logger(), "录音结束: %.1fs (%s)", dur, speech ? "有声" : "无声");
    if (dur >= 0.3 && save_recordings_) {
      // 存 WAV 便于回听/测试
      std::filesystem::create_directories(recordings_dir_);
      std::string path = recordings_dir_ + "/ptt_" + std::to_string(nowMs()) + ".wav";
      writeWav(path, pcm, 16000);
      RCLCPP_INFO(get_logger(), "录音已保存: %s", path.c_str());
    }
    if (dur < 0.8 || !connected_) {
      return;
    }
    json j = {{"robotId", robot_id_}, {"ts", nowMs()}, {"format", "pcm_s16le"},
      {"sampleRate", 16000}, {"channels", 1}, {"data", base64Encode(pcm)}};
    mqttPub(prefix_ + "/robots/" + robot_id_ + "/audio", j.dump(), 1, false);
    RCLCPP_INFO(get_logger(), "语音片段已上传 (%.1fs, %.0fKB)",
      dur, pcm.size() * 2 / 1024.0);
  }

  // ================= 语音下行：robots/{id}/tts -> piper 播报 =================
  void enqueueTts(const std::string & text)
  {
    if (text.empty()) {
      return;
    }
    {
      std::lock_guard<std::mutex> lk(tts_mutex_);
      tts_queue_.push(text);
    }
    tts_cv_.notify_one();
  }

  void ttsWorker()
  {
    while (rclcpp::ok()) {
      std::string text;
      {
        std::unique_lock<std::mutex> lk(tts_mutex_);
        tts_cv_.wait(lk, [this] {return !tts_queue_.empty() || !rclcpp::ok();});
        if (tts_queue_.empty()) {
          continue;
        }
        text = tts_queue_.front();
        tts_queue_.pop();
      }
      RCLCPP_INFO(get_logger(), "TTS 播报: %s", text.c_str());
      const std::string inFile = "/tmp/qbot_tts_in.txt";
      const std::string outFile = "/tmp/qbot_tts.wav";
      {
        std::ofstream f(inFile);
        f << text << '\n';
      }
      const std::string synth = piper_bin_ + " -m " + piper_model_ +
        " -f " + outFile + " < " + inFile + " 2>/dev/null";
      if (std::system(synth.c_str()) == 0) {
        std::system(("aplay -q " + outFile + " 2>/dev/null").c_str());
      } else {
        RCLCPP_WARN(get_logger(), "TTS 合成失败（piper 不可用？）");
      }
    }
  }

  // ================= 成员 =================
  std::string broker_host_, prefix_, robot_id_, robot_name_, robot_model_,
    points_json_, zones_json_, facilities_json_;
  int broker_port_, cam_quality_;
  double map_offset_x_, map_offset_y_, map_width_, map_height_;
  int64_t start_ms_;
  json tasks_;
  std::vector<Point> points_;
  std::vector<Facility> facilities_;

  mosquitto * mosq_ = nullptr;
  std::atomic<bool> connected_{false};
  std::mt19937 rng_;

  std::mutex pose_mutex_, tasks_mutex_;
  bool have_pose_ = false;
  double last_t_ = 0, last_x_ = 0, last_y_ = 0, heading_ = 0, speed_ = 0;

  bool estop_ = false, nav_active_ = false;
  int current_task_id_ = -1;
  std::string current_task_title_, inspection_stage_;
  std::mutex command_mutex_;
  std::deque<json> commands_;
  std::deque<std::string> recent_commands_;
  std::unordered_set<std::string> seen_commands_;
  std::function<void()> cancel_goal_;
  bool cancel_requested_ = false;
  uint64_t execution_ = 0;
  std::optional<int64_t> lookup_pending_;
  std::string lookup_cmd_id_, lookup_window_id_;
  std::chrono::steady_clock::time_point lookup_deadline_;
  int alarm_id_ = 0;

  // 仿真传感器状态
  double battery_ = 96.0, motor_temp_ = 31.0, signal_ = -52.0;
  bool charging_ = false, low_batt_warned_ = false;
  int64_t last_sim_ms_ = 0;

  rclcpp::Subscription<geometry_msgs::msg::PoseStamped>::SharedPtr pose_sub_;
  rclcpp::Subscription<sensor_msgs::msg::Image>::SharedPtr img_sub_;
  rclcpp::Subscription<std_msgs::msg::Bool>::SharedPtr ptt_sub_;
  rclcpp::Publisher<std_msgs::msg::Bool>::SharedPtr estop_pub_;
  rclcpp_action::Client<NavigateToPose>::SharedPtr nav_client_;
  rclcpp_action::Client<InspectPoint>::SharedPtr inspection_client_;
  rclcpp::Client<ObservationLookup>::SharedPtr observation_client_;
  rclcpp::TimerBase::SharedPtr telemetry_timer_, facility_timer_, site_map_timer_, command_timer_;

  // 视频推流
  std::string stream_push_url_, stream_play_url_;
  int stream_fps_ = 10, stream_bitrate_ = 800;
  int64_t last_stream_ms_ = 0;
  int64_t stream_t0_ms_ = 0;   // PTS 墙钟零点（管线创建时刻）
  int64_t last_mqtt_frame_ms_ = 0;
  GstElement * gst_pipeline_ = nullptr;
  GstElement * gst_appsrc_ = nullptr;
  GstBus * gst_bus_ = nullptr;

  // 语音链路状态
  bool voice_enabled_, save_recordings_;
  std::string mic_device_, piper_bin_, piper_model_, recordings_dir_;
  double vad_threshold_, rec_max_s_;
  std::atomic<bool> recording_{false};
  std::atomic<bool> stop_requested_{false};
  std::thread tts_thread_;
  std::mutex tts_mutex_;
  std::condition_variable tts_cv_;
  std::queue<std::string> tts_queue_;
};

int main(int argc, char ** argv)
{
  rclcpp::init(argc, argv);
  rclcpp::spin(std::make_shared<MqttBridge>());
  rclcpp::shutdown();
  return 0;
}
