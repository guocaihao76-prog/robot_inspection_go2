<!-- CODEX_VERSION_README:START -->

# Class9 锅炉单测点巡检

## 版本概览

本版本从 Class9 课程工作目录隔离复制，接入锅炉测点 `pt-boiler-1` 和设备 `f1`。导航和定位在原四足仿真底座中运行。对准、声光热输入及判定使用明确标记的合成回放样本。目录复制的来源和回退目录见 `.codex-isolation.json`。

## 原有结构

Gazebo、CHAMP 和 ROS–Gazebo 桥接提供四足底座。主 Launch 启动在线 SLAM、Nav2 导航和探索。MQTT 桥将所有点位任务转成导航，导航成功后更新看板任务快照。

## 本次修改

MQTT 桥将 `inspection` 分流到巡检 Action，普通移动或充电仍使用 Nav2。导航到位后依次发布 `arrived`、`aligning_replay`、`sampling_replay`、`saving`。保存工作由单个后台作业执行，成功写入 SQLite 后巡检 Action 才返回成功。导航和巡检回调按本次执行标识核对，取消只针对当前 ROS 目标。MQTT 使用最近 512 条指令 ID 在本进程内去重。

## 当前结构

`inspection:=true` 使用已保存的厂区地图、Map Server 和 AMCL，关闭在线 SLAM 与自主探索。原 Launch 默认仍使用原建图路线。AMCL 以原仿真出生点 `(0, 0, 0)` 初始化。地图栅格中出生点和锅炉停车点 `(-6.5, 0)` 相邻 0.25 米范围内是空闲栅格。

看板执行期间继续读取既有 `state.currentTask` 和 `working` 状态，可选显示新增的 `inspectionStage`。保存成功后，`fleet/tasks` 该条任务新增 `observationWindowId`，桥接节点同时向 `{P}/robots/{robotId}/inspection/result` 发送完整记录。记录包含任务、设备、测点、窗口时间、回放有效性、摘要及原始文件索引。纳秒时间使用字符串传输以保留精度。

## 关键文件

- `src/factory_inspection/action/InspectPoint.action`、`src/factory_inspection/srv/GetObservation.srv` 定义巡检和记录查询接口。
- `src/factory_inspection/src/inspection_node.cpp` 管理任务状态，调用 Nav2，并后台落盘。
- `src/factory_inspection/data/boiler_replay.json` 是锅炉测点的合成回放输入。
- `src/factory_inspection/inspection_storage/` 包含已移植的易播 SQLite 层及存储接口。该目录的 README 描述事务及检索行为。
- `src/factory_inspection/CMakeLists.txt` 和 `src/factory_inspection/package.xml` 定义新包、接口生成及 SQLite 依赖。
- `src/quadruped_mqtt_bridge/src/mqtt_bridge_node.cpp` 接入巡检、任务去重、取消、查询与结果回传。其 `CMakeLists.txt` 和 `package.xml` 声明新包依赖。
- `src/quadruped_sim/launch/quadruped_champ.launch.py`、`config/nav2.yaml` 配置固定地图巡检。包内 `maps/factory_map.yaml` 和 `maps/factory_map.pgm` 是根目录地图副本，`setup.py` 与 `package.xml` 声明资源安装和依赖。
- `MQTT-INTERFACE.md` 记录巡检阶段、结果及回查消息。

## 训练与测试

本项目是仿真应用。验收需要 ROS 2 Jazzy、原 Class9 依赖、SQLite 开发库、Gazebo 和 MQTT Broker。在 Linux 工作区安装这些依赖并构建后，可用下列 Launch 参数切换巡检模式。

```bash
ros2 launch quadruped_sim quadruped_champ.launch.py +  inspection:=true voice:=false mqtt_broker:=127.0.0.1
```

从看板按原协议发布类型为 `inspection`、目标为 `pt-boiler-1` 的任务。观察机器人到位后仍显示执行中，直到保存阶段结束才收到 `completed`。使用结果中的窗口 ID 回查摘要及 `raw/<window_id>.json`，并用同一个 `cmdId` 重发 assign 检查是否避免重复执行。首次使用固定地图时，在 RViz 对照 scan 与地图确认初始定位。

## 验证结果

Launch 和 setup.py 通过 Python 语法检查，三个包清单及回放 JSON 可解析。 隔离副本的存储层通过 Linux C++11 语法检查。 当前 WSL 无 ROS 2 Jazzy 开发环境，ROS 2 C++ 源码语法及接口生成未验证。未运行构建、Gazebo、Nav2 或 MQTT 联调。

## 服务器交接

部署范围是上面列出的三个 ROS 2 包及接口文档。新增系统依赖为 SQLite 开发库，并使用现有 ROS 接口生成、Nav2 和 JSON 依赖。无需在目标机删除原文件。本次未上传或运行远端构建。

## 已知限制与回退

首版仅支持一个锅炉测点的回放。原代码没有看板前端，当前提供 MQTT 回查协议和 ROS Service，可由看板接入调用。没有实机云台、TF2 定向、实时传感器采集，也没有跨重启的指令去重或 MQTT 断线补发。保存阶段若收到取消，已经写入的历史记录可保留，该任务不会再回报完成。返回清单里的 `source_path` 即可使用原 Class9。

<!-- CODEX_VERSION_README:END -->
