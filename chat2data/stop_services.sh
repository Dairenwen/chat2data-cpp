#!/usr/bin/env bash

# 按启动顺序的逆序停止当前构建目录中的子服务，支持脚本和手动启动的进程。
# 用法：./stop_services.sh [构建目录]，默认使用项目下的 build。
set -u
set -o pipefail

project_dir="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd)" || exit 1
if [[ "${1:-}" == "--help" || "${1:-}" == "-h" ]]; then
    printf '用法：%s [构建目录]\n默认构建目录：%s/build\n' "$0" "$project_dir"
    exit 0
fi
if (( $# > 1 )); then
    printf '参数过多，请使用 %s --help 查看用法。\n' "$0" >&2
    exit 2
fi
build_dir="${1:-$project_dir/build}"
if ! build_dir="$(cd -- "$build_dir" && pwd)"; then
    printf '构建目录不存在或无法访问。\n' >&2
    exit 1
fi

failed=0

# 核对完整路径，兼容开发容器中通过 QEMU 运行的服务及脚本测试进程。
matches_service()
{
    local pid="$1"
    local expected="$2"
    local executable
    local command
    local cwd
    local -a args=()

    executable="$(readlink -- "/proc/$pid/exe" 2>/dev/null)" || return 1
    if [[ "${executable% (deleted)}" == "$expected" ]]; then
        return 0
    fi
    mapfile -d '' -t args 2>/dev/null <"/proc/$pid/cmdline" || return 1
    command="${args[0]:-}"
    case "${command##*/}" in
        qemu-*|bash|sh) command="${args[1]:-}" ;;
    esac
    [[ -n "$command" ]] || return 1
    if [[ "$command" != /* ]]; then
        cwd="$(readlink -- "/proc/$pid/cwd" 2>/dev/null)" || return 1
        command="$cwd/$command"
    fi
    [[ "$(readlink -m -- "$command")" == "$expected" ]]
}

stop_service()
{
    local executable
    executable="$(readlink -m -- "$build_dir/$1/$2")"
    local name="$3"
    local entry
    local pid
    local attempt
    local found=0

    for entry in /proc/[0-9]*; do
        pid="${entry##*/}"
        matches_service "$pid" "$executable" || continue
        found=1
        if ! kill -TERM "$pid" 2>/dev/null; then
            if matches_service "$pid" "$executable"; then
                printf '[停止失败] %s，PID %s，请检查进程权限。\n' "$name" "$pid" >&2
                failed=$((failed + 1))
            fi
            continue
        fi

        # 先等待正常退出，超过十秒仍存活的同一服务进程再强制停止。
        for ((attempt = 0; attempt < 10; attempt++)); do
            matches_service "$pid" "$executable" || break
            sleep 1
        done
        if matches_service "$pid" "$executable"; then
            printf '[强制停止] %s，PID %s，正常退出等待已超时。\n' "$name" "$pid" >&2
            if ! kill -KILL "$pid" 2>/dev/null; then
                printf '[停止失败] %s，PID %s。\n' "$name" "$pid" >&2
                failed=$((failed + 1))
                continue
            fi
            sleep 0.1
            if matches_service "$pid" "$executable"; then
                printf '[停止失败] %s，PID %s 仍在运行。\n' "$name" "$pid" >&2
                failed=$((failed + 1))
                continue
            fi
        fi
        printf '[已停止] %s，PID %s。\n' "$name" "$pid"
    done
    if (( found == 0 )); then
        printf '[未运行] %s。\n' "$name"
    fi
}

stop_service svc_gatewayService gateway_service "网关子服务"
stop_service svc_fileService file_service "文件子服务"
stop_service svc_aiService ai_service "AI 子服务"
stop_service svc_dbService db_service "存储子服务"
stop_service svc_excelParseService excel_parse_service "Excel 解析子服务"
stop_service svc_userService user_service "用户子服务"
stop_service svc_notifyService notify_service "通知子服务"

if (( failed > 0 )); then
    exit 1
fi
