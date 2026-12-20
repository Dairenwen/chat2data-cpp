#!/usr/bin/env bash

# 按依赖顺序启动业务子服务，日志输出到当前终端，脚本持续等待子进程。
# 用法：./start_services.sh [构建目录]，默认使用项目下的 build。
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
    printf '构建目录不存在或无法访问，请先完成编译。\n' >&2
    exit 1
fi
config_dir="$project_dir/../config/local"
for service in notify user excel db ai file gateway; do
    if [[ ! -r "$config_dir/$service.flags" ]]; then
        printf '缺少 %s.flags，请在仓库根目录运行 python3 scripts/configure.py --local 并填写配置。\n' "$service" >&2
        exit 1
    fi
done
started=0
failed=0
pids=()

# 退出时向本脚本仍在运行的子进程发送 SIGTERM，并等待服务清理资源。
cleanup()
{
    local pid
    for pid in $(jobs -pr); do
        kill -TERM "$pid" 2>/dev/null || true
    done
    wait
}
trap cleanup EXIT
trap 'exit 130' INT
trap 'exit 143' TERM

# 每个服务在自身的构建目录运行，启动失败后继续处理下一项。
start_service()
{
    local module="$1"
    local binary="$2"
    local name="$3"
    local executable="$build_dir/$module/$binary"
    local pid
    local status

    if [[ ! -f "$executable" ]]; then
        printf '[跳过] %s，找不到可执行文件：%s\n' "$name" "$executable" >&2
        failed=$((failed + 1))
        return
    fi
    if [[ ! -x "$executable" ]]; then
        printf '[跳过] %s，文件缺少执行权限：%s\n' "$name" "$executable" >&2
        failed=$((failed + 1))
        return
    fi

    # 子服务并发运行并共享终端输出，脚本在启动完成后统一等待。
    (
        cd -- "$build_dir/$module" || exit 1
        local service="${binary%_service}"
        if [[ "$service" == excel_parse ]]; then service=excel; fi
        exec "./$binary" "--flagfile=$config_dir/$service.flags" </dev/null
    ) &
    pid=$!

    # 观察启动初期的退出情况；存活进程的业务就绪状态由服务自身日志说明。
    sleep 1
    if kill -0 "$pid" 2>/dev/null; then
        started=$((started + 1))
        pids+=("$pid")
        printf '[已启动进程] %s，PID %s\n' "$name" "$pid"
    else
        wait "$pid"
        status=$?
        failed=$((failed + 1))
        printf '[启动失败] %s，进程已退出，退出码 %s\n' "$name" "$status" >&2
    fi
}

start_service svc_notifyService notify_service "通知子服务"
start_service svc_userService user_service "用户子服务"
start_service svc_excelParseService excel_parse_service "Excel 解析子服务"
start_service svc_dbService db_service "存储子服务"
start_service svc_aiService ai_service "AI 子服务"
start_service svc_fileService file_service "文件子服务"
start_service svc_gatewayService gateway_service "网关子服务"

printf '\n启动检查结束，已启动进程 %s 个，跳过或失败 %s 个。\n' "$started" "$failed"
if (( started > 0 )); then
    printf '日志持续输出到当前终端，按 Ctrl+C 停止本次启动的服务。\n'
    for pid in "${pids[@]}"; do
        if wait "$pid"; then
            printf '[进程已退出] PID %s\n' "$pid"
        else
            status=$?
            failed=$((failed + 1))
            printf '[进程异常退出] PID %s，退出码 %s\n' "$pid" "$status" >&2
        fi
    done
fi
if (( failed > 0 )); then
    exit 1
fi
