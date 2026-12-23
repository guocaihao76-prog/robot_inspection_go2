# 巡检观测记录存储库

该库保存一个观测窗口的分析摘要、采样时间及原始文件标识。MQTT 结果和运维查询可以用同一个 `window_id` 读取这条记录。源代码位于独立目录，ROS 2 巡检软件包接入点待源码确认。

## 复用范围

`eplay_db/` 来自易播原 SVN 工作副本的 `CDatabaseClient`、`Sqlite3Client` 及其依赖。连接、事务回滚和资源清理沿用原实现。移植副本切换到系统 SQLite 头文件，移除了本地 socket 日志依赖，并新增 `Sqlite3Client::Prepare()`，供存储层绑定任务、测点、窗口和文件数据。参数绑定与事务行为依据 [SQLite 语句接口](https://www.sqlite.org/c3ref/prepare.html)、[参数绑定](https://www.sqlite.org/c3ref/bind_blob.html) 和 [事务说明](https://www.sqlite.org/lang_transaction.html)。

## 接入观测窗口

把此目录放入巡检软件包的源码树。已有 ROS 2 目标可用下面两行接入，将目标名替换为实际值。需要系统 SQLite 开发库。

```cmake
add_subdirectory(inspection_storage)
target_link_libraries(your_inspection_target PRIVATE inspection_storage)
```

1. 启动时调用 `InspectionStore::Open()`，传入可写的本地数据库文件路径。建表完成后再接收新任务。
2. 观测窗口关闭后，将分析和文件写入交给后台作业。原始文件完成落盘后，以 `task_id`、`point_id`、`window_id` 和文件标识组装 `Observation` 并调用 `SaveObservation()`。时间字段统一使用 Unix 时间戳纳秒。
3. 后台作业返回状态和原始任务、步骤、窗口标识。编排器核对当前步骤后推进。只有 `Ok` 或 `AlreadySaved` 才可按成功结果回传 MQTT。`Busy` 可交由后台有限重试。其他错误交由编排器记录失败原因。导航完成、取消和故障仍由巡检状态机直接处理。
4. 运维按测点调用 `FindByPoint(point_id, limit, ...)`，按窗口结束时间倒序取记录。按结果中的 `window_id` 调用 `FindByWindow()`，可取得摘要及对应的全部原始文件索引。

## 保存语义

- 一条观测和对应的文件索引在同一 SQLite 事务中提交。相同窗口及相同字段重试返回 `AlreadySaved`。同一窗口携带不同数据返回 `Conflict`，保留原记录。
- 文件标识由巡检侧解析。文件写入与数据库提交属于两步。进程在中间退出时，巡检侧可以用同一窗口补写记录，或清理未关联文件。
- 同一存储实例的读写串行化，数据库锁忙等待上限为 200 毫秒。查询和保存应放到 ROS 2 回调以外的工作路径。

## 单测点验收

用一条任务、一个测点和一份回放样本，从 MQTT 下发任务，经巡检 Action 完成观测窗口并保存。收到 MQTT 结果后，用同一个 `window_id` 从窗口查询取回分析摘要及全部文件标识，再验证测点查询包含该窗口。重复写入同样的记录应返回 `AlreadySaved`，测点查询仍只有一条窗口记录。
