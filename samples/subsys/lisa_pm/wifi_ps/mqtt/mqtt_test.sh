#!/bin/bash
# wifi_ps + MQTT 示例 - Mosquitto broker 配置与测试脚本
# 用法:
#   ./mqtt_test.sh setup    - 配置并启动 Mosquitto Broker
#   ./mqtt_test.sh sub      - 订阅设备发布的消息
#   ./mqtt_test.sh pub      - 向设备发送测试命令
#   ./mqtt_test.sh status   - 查看 Broker 状态
#   ./mqtt_test.sh stop     - 停止 Broker

set -e

BROKER_IP=$(ip -4 addr show | grep -oP 'inet \K[0-9.]+' | grep -v '127.0.0.1' | head -1)
BROKER_PORT=1883
TOPIC_PUB="arcs/test/pub"
TOPIC_SUB="arcs/test/sub"
CONF_FILE="/etc/mosquitto/conf.d/wifi_ps_mqtt.conf"

case "${1:-help}" in
setup)
    echo "=== 配置 Mosquitto MQTT Broker ==="
    sudo tee "$CONF_FILE" > /dev/null << 'EOF'
listener 1883 0.0.0.0
allow_anonymous true
EOF
    echo "[OK] 配置已写入 $CONF_FILE"
    sudo systemctl restart mosquitto
    sleep 1
    if systemctl is-active --quiet mosquitto; then
        echo "[OK] Mosquitto 已启动"
        echo ""
        echo "=== 连接信息 ==="
        echo "  Broker IP:   $BROKER_IP"
        echo "  Broker Port: $BROKER_PORT"
        echo ""
        echo "请把 src/main.c 中的 MQTT_BROKER_HOST 改为: $BROKER_IP"
    else
        echo "[FAIL] Mosquitto 启动失败"
        sudo systemctl status mosquitto
        exit 1
    fi
    ;;

sub)
    echo "=== 订阅设备发布的消息 (${TOPIC_PUB}) ==="
    mosquitto_sub -h "$BROKER_IP" -p "$BROKER_PORT" -t "$TOPIC_PUB" -v
    ;;

pub)
    MSG="${2:-ping}"
    echo "=== 向设备发送命令: ${MSG} ==="
    mosquitto_pub -h "$BROKER_IP" -p "$BROKER_PORT" -t "$TOPIC_SUB" -m "$MSG"
    echo "[OK] 已发送到 ${TOPIC_SUB}: ${MSG}"
    ;;

status)
    echo "=== Mosquitto 状态 ==="
    systemctl is-active mosquitto && echo "状态: 运行中" || echo "状态: 已停止"
    echo "本机 IP: $BROKER_IP"
    echo "监听端口: $BROKER_PORT"
    ;;

stop)
    sudo systemctl stop mosquitto
    echo "[OK] Mosquitto 已停止"
    ;;

help|*)
    echo "wifi_ps + MQTT 示例测试工具"
    echo ""
    echo "用法: $0 <command> [args]"
    echo ""
    echo "命令:"
    echo "  setup     配置并启动 Mosquitto Broker (需要 sudo)"
    echo "  sub       订阅设备发布的消息"
    echo "  pub [msg] 向设备发送命令"
    echo "  status    查看 Broker 状态"
    echo "  stop      停止 Broker"
    ;;
esac
