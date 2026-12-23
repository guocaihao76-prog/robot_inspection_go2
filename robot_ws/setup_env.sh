#!/usr/bin/env bash
#===========================================================================
# 四足巡检机器人课程 · 环境一键安装脚本
# 对应课程: 1.2 环境配置
# 适用系统: Ubuntu 24.04 (noble) x86_64，裸机或虚拟机均可
#
# 用法:
#   chmod +x setup_env.sh
#   ./setup_env.sh                  标准安装
#   ./setup_env.sh --mirror tuna    使用清华镜像源（国内机房推荐）
#   ./setup_env.sh --with-piper     附带安装 piper 中文语音合成（第 8 章用）
#   ./setup_env.sh --ws ~/class9    指定课程工作区（默认自动探测）
#
# 脚本幂等：重复运行安全，已安装的组件会自动跳过。
# 注意: 本脚本不分发课程代码，请先把课程代码包解压到工作区（应能看到 src/ 目录）。
#===========================================================================
set -euo pipefail

MIRROR=""
WITH_PIPER=0
WS=""
LOG_FILE="setup_env_$(date +%Y%m%d_%H%M%S).log"

# 日志同时写终端和文件（安装日志勿删）
exec > >(tee -a "$LOG_FILE") 2>&1

say()  { echo -e "\n\033[1;36m==> [$1] $2\033[0m"; }
ok()   { echo -e "\033[1;32m    [OK] $1\033[0m"; }
warn() { echo -e "\033[1;33m    [警告] $1\033[0m"; }
die()  { echo -e "\033[1;31m    [失败] $1\033[0m"; echo "完整日志见: $LOG_FILE"; exit 1; }

#------------------------- 参数解析 -------------------------
while [[ $# -gt 0 ]]; do
  case "$1" in
    --mirror)     MIRROR="$2"; shift 2 ;;
    --with-piper) WITH_PIPER=1; shift ;;
    --ws)         WS="$2"; shift 2 ;;
    -h|--help)    sed -n '2,16p' "$0"; exit 0 ;;
    *) die "未知参数: $1（用 --help 看用法）" ;;
  esac
done

#------------------------- 阶段 0: 安装前检查 -------------------------
say "0/7" "安装前检查"

[[ $EUID -eq 0 ]] && die "请不要用 root 直接运行，脚本会在需要时自己调用 sudo"
source /etc/os-release
[[ "${UBUNTU_CODENAME:-}" == "noble" ]] || die "本课程环境仅支持 Ubuntu 24.04(noble)，当前: ${PRETTY_NAME:-未知}"
ok "系统: $PRETTY_NAME"

# 工作区探测：脚本所在目录有 src/ 就用它，否则看 --ws
SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
if [[ -z "$WS" ]]; then
  if [[ -d "$SCRIPT_DIR/src" ]]; then WS="$SCRIPT_DIR"
  elif [[ -d "$PWD/src" ]];    then WS="$PWD"
  else die "没找到课程工作区（缺 src/ 目录）。请解压课程代码包后用 --ws 指定，如: ./setup_env.sh --ws ~/class9"
  fi
fi
[[ -d "$WS/src" ]] || die "$WS 下没有 src/ 目录，课程代码包未解压？"
ok "工作区: $WS"

sudo -v || die "需要 sudo 权限"
MEM_GB=$(awk '/MemTotal/ {printf "%d", $2/1024/1024}' /proc/meminfo)
CORES=$(nproc)
ok "硬件: ${CORES} 核 / ${MEM_GB} GB 内存"
[[ $MEM_GB -lt 6 ]] && warn "内存小于 6GB，编译阶段已自动降速；若编译被杀(OOM)请先加 swap"
if systemd-detect-virt -q 2>/dev/null; then
  warn "检测到虚拟机 ($(systemd-detect-virt))：Gazebo 将使用软件渲染，画面偏慢属正常现象，不影响课程"
fi
DF_GB=$(df -BG "$WS" | awk 'NR==2 {gsub("G","",$4); print $4}')
[[ "$DF_GB" -lt 15 ]] && warn "磁盘剩余 ${DF_GB}GB，建议至少 15GB"

# 国内镜像：ROS 软件源与 pip 源切换
ROS_APT_URL="http://packages.ros.org/ros2/ubuntu"
PIP_ARGS=()
if [[ "$MIRROR" == "tuna" ]]; then
  ROS_APT_URL="https://mirrors.tuna.tsinghua.edu.cn/ros2/ubuntu"
  PIP_ARGS=(-i https://pypi.tuna.tsinghua.edu.cn/simple)
  ok "使用清华镜像源"
fi

#------------------------- 阶段 1: 基础工具 -------------------------
say "1/7" "基础工具（curl/git/编译器/colcon/venv）"
sudo apt update
sudo apt install -y curl gnupg lsb-release software-properties-common \
  build-essential cmake git python3-pip python3-venv python3-colcon-common-extensions
ok "基础工具就绪"

#------------------------- 阶段 2: ROS 2 Jazzy -------------------------
say "2/7" "ROS 2 Jazzy 软件源与核心包"
if [[ ! -f /etc/apt/sources.list.d/ros2.list ]]; then
  sudo curl -sSL https://raw.githubusercontent.com/ros/rosdistro/master/ros.key \
    -o /usr/share/keyrings/ros-archive-keyring.gpg \
    || die "ROS GPG key 下载失败（网络问题？试试 --mirror tuna 或手机热点）"
  echo "deb [arch=$(dpkg --print-architecture) signed-by=/usr/share/keyrings/ros-archive-keyring.gpg] ${ROS_APT_URL} ${UBUNTU_CODENAME} main" \
    | sudo tee /etc/apt/sources.list.d/ros2.list > /dev/null
  sudo apt update
  ok "ROS 软件源已添加"
else
  ok "ROS 软件源已存在，跳过"
fi

sudo apt install -y \
  ros-jazzy-ros-base \
  ros-jazzy-rviz2 \
  ros-jazzy-xacro \
  ros-jazzy-robot-state-publisher \
  ros-jazzy-joint-state-publisher \
  ros-jazzy-teleop-twist-keyboard \
  ros-jazzy-ros-gz \
  ros-jazzy-slam-toolbox \
  ros-jazzy-navigation2 \
  ros-jazzy-nav2-bringup \
  ros-jazzy-cv-bridge \
  || die "ROS 包安装失败，检查网络后重跑本脚本（幂等，放心重跑）"
ok "ROS 2 Jazzy 安装完成（ros-gz 会自动带入 Gazebo Harmonic）"

#------------------------- 阶段 3: 项目依赖 -------------------------
say "3/7" "项目依赖（MQTT 开发库 / JSON / 音频 / GStreamer 推流）"
sudo apt install -y \
  mosquitto mosquitto-clients libmosquitto-dev \
  nlohmann-json3-dev alsa-utils \
  libgstreamer1.0-dev libgstreamer-plugins-base1.0-dev \
  gstreamer1.0-plugins-good gstreamer1.0-plugins-bad \
  gstreamer1.0-plugins-ugly gstreamer1.0-rtsp
ok "依赖安装完成（mosquitto 已作为本地调试 broker 自动启动）"

#------------------------- 阶段 4: 编译课程工作区 -------------------------
say "4/7" "编译课程工作区（最耗时的一步，虚拟机约 5~15 分钟）"
# 内存小就少开并行，防止编译 OOM 被杀
WORKERS=$CORES
[[ $MEM_GB -lt 8 ]] && WORKERS=2
[[ $MEM_GB -lt 4 ]] && WORKERS=1
echo "    并行编译数: $WORKERS"
(
  source /opt/ros/jazzy/setup.bash
  cd "$WS"
  colcon build --symlink-install --parallel-workers "$WORKERS"
) || die "编译失败。把 $LOG_FILE 发给助教，或询问ai，或先检查是不是内存不足(OOM)"
ok "编译完成: champ / quadruped_sim / quadruped_explorer / quadruped_mqtt_bridge"

#------------------------- 阶段 5: bashrc 环境变量 -------------------------
say "5/7" "写入 ~/.bashrc 环境变量"
add_once() { grep -qxF "$1" ~/.bashrc || echo "$1" >> ~/.bashrc; }
add_once "source /opt/ros/jazzy/setup.bash"
add_once "source $WS/install/setup.bash"
ok "已写入（新开终端自动生效；当前终端请执行: source ~/.bashrc）"

#------------------------- 阶段 6: piper 语音（可选） -------------------------
if [[ $WITH_PIPER -eq 1 ]]; then
  say "6/7" "piper 中文语音合成（第 8 章用，现在不装以后可单独补）"
  python3 -m venv ~/venvs/piper
  ~/venvs/piper/bin/pip install --upgrade pip "${PIP_ARGS[@]}"
  ~/venvs/piper/bin/pip install piper-tts "${PIP_ARGS[@]}" \
    || die "piper 安装失败（纯语音组件，不影响主课程，可跳过）"
  mkdir -p "$WS/models/piper"
  MS_BASE="https://modelscope.cn/models/Trelis/piper-zh-cn-huayan-medium/resolve/master"
  curl -L "$MS_BASE/zh_CN-huayan-medium.onnx"      -o "$WS/models/piper/zh_CN-huayan-medium.onnx" \
    && curl -L "$MS_BASE/zh_CN-huayan-medium.onnx.json" -o "$WS/models/piper/zh_CN-huayan-medium.onnx.json" \
    && ok "中文语音模型已下载到 models/piper/" \
    || warn "模型下载失败，第 8 章前找老师拷贝 models/piper/ 即可"
else
  say "6/7" "跳过 piper 语音（第 8 章前用 --with-piper 单独补装）"
fi

#------------------------- 阶段 7: 安装验证 -------------------------
say "7/7" "安装验证（1.2 作业：把下面四行截图存档）"
source /opt/ros/jazzy/setup.bash
FAIL=0
echo "---------- 验证输出开始 ----------"
ros2 --version                       && ok "ros2 正常" || { warn "ros2 未找到"; FAIL=1; }
gz sim --version                     && ok "gazebo 正常" || { warn "gz 未找到"; FAIL=1; }
mosquitto -h | head -1               && ok "mosquitto 正常" || { warn "mosquitto 未找到"; FAIL=1; }
( cd "$WS" && source install/setup.bash && ros2 pkg list | grep -E "quadruped|champ" ) \
                                     && ok "课程功能包已注册" || { warn "功能包未注册，请重开终端再试"; FAIL=1; }
echo "---------- 验证输出结束 ----------"

echo
if [[ $FAIL -eq 0 ]]; then
  echo -e "\033[1;32m全部完成！下一步：预习 1.3 节，运行自检脚本做深度验证。\033[0m"
else
  echo -e "\033[1;33m存在未通过项：重开终端后重跑本脚本验证段；仍失败则带 $LOG_FILE 找助教或询问ai。\033[0m"
fi
