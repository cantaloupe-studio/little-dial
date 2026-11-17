#!/usr/bin/env python3
"""Read the signed-in account's quota windows through Codex App Server."""

import asyncio
import json
import shutil
import sys
from datetime import datetime, timedelta, timezone
from pathlib import Path

BEIJING = timezone(timedelta(hours=8))
UNKNOWN = "未提供"
READ_METHOD = "account/rateLimits/read"
# The desktop app bundles Codex even when Terminal has no codex on PATH.
BUNDLED_CODEX = Path(
    "/Applications/ChatGPT.app/Contents/Resources/codex-cli/"
    "CodexCLI.app/Contents/MacOS/codex"
)


class ProbeError(Exception):
    pass


async def send(process, **message):
    process.stdin.write(json.dumps(message).encode("utf-8") + b"\n")
    await process.stdin.drain()


async def receive(process, request_id, method):
    while line := await process.stdout.readline():
        reply = json.loads(line)
        if reply.get("id") != request_id or "method" in reply:
            continue
        if "error" in reply:
            # Keep only the RPC code. Upstream error text can include account details.
            code = reply["error"].get("code")
            raise ProbeError(f"{method} 失败（RPC 错误码 {code}）")
        if isinstance(reply.get("result"), dict):
            return reply["result"]
        raise ProbeError(f"{method} 返回了无法识别的结果")
    raise ProbeError(f"等待 {method} 时，查询进程已退出")


async def stop(process):
    process.stdin.close()
    try:
        await asyncio.wait_for(process.wait(), timeout=2)
    except asyncio.TimeoutError:
        process.kill()
        await process.wait()


async def read_limits():
    executable = str(BUNDLED_CODEX) if BUNDLED_CODEX.is_file() else shutil.which("codex")
    if not executable:
        raise ProbeError("找不到已安装的 Codex CLI")
    process = await asyncio.create_subprocess_exec(
        executable, "app-server", "--listen", "stdio://",
        stdin=asyncio.subprocess.PIPE,
        stdout=asyncio.subprocess.PIPE,
        stderr=asyncio.subprocess.DEVNULL,
    )
    method = "initialize"
    try:
        await send(
            process, id=1, method=method,
            params={"clientInfo": {
                "name": "codex_usage_probe",
                "title": "Codex Usage Probe",
                "version": "1.0.0",
            }},
        )
        await asyncio.wait_for(receive(process, 1, method), timeout=15)
        await send(process, method="initialized", params={})
        method = READ_METHOD
        await send(process, id=2, method=method, params={"excludeResetCreditDetails": True})
        result = await asyncio.wait_for(receive(process, 2, method), timeout=30)
        return result, datetime.now(BEIJING)
    except asyncio.TimeoutError:
        raise ProbeError(f"等待 {method} 超时") from None
    except (BrokenPipeError, ConnectionResetError):
        raise ProbeError(f"{method} 期间，查询进程断开了连接") from None
    except (ValueError, UnicodeError):
        raise ProbeError(f"{method} 的响应无法解析") from None
    finally:
        await stop(process)


def quota_buckets(result):
    buckets = result.get("rateLimitsByLimitId")
    if isinstance(buckets, dict) and buckets:
        return buckets.items()
    legacy = result.get("rateLimits")
    if isinstance(legacy, dict):
        return [(legacy.get("limitId"), legacy)]
    raise ProbeError("接口响应中未提供额度类别")


def duration(seconds):
    days, seconds = divmod(int(seconds), 86400)
    hours, seconds = divmod(seconds, 3600)
    minutes, seconds = divmod(seconds, 60)
    return "".join(
        f"{value}{unit}" for value, unit in
        [(days, "天"), (hours, "小时"), (minutes, "分"), (seconds, "秒")]
        if value
    ) or "0秒"


def show_limits(result, read_at):
    buckets = quota_buckets(result)
    print(f"本次读取时间（北京时间）  {read_at:%Y-%m-%d %H:%M:%S}")
    print(f"服务端数据更新时间  {UNKNOWN}")
    for bucket_id, snapshot in buckets:
        snapshot = snapshot or {}
        limit_id = snapshot.get("limitId") or bucket_id or UNKNOWN
        name = snapshot.get("limitName") or UNKNOWN
        print(f"\n类别 {limit_id}  |  名称 {name}")
        for key, label in (("primary", "主窗口"), ("secondary", "次窗口")):
            window = snapshot.get(key)
            if window is None:
                print(f"  {label}  {UNKNOWN}")
                continue
            minutes = window.get("windowDurationMins")
            length = f"{minutes} 分钟（{duration(minutes * 60)}）" if minutes is not None else UNKNOWN
            used = window.get("usedPercent")
            used_text = f"{used:g}%" if used is not None else UNKNOWN
            remaining = f"{100 - used:g}%" if used is not None else UNKNOWN
            timestamp = window.get("resetsAt")
            reset_text = countdown = UNKNOWN
            if timestamp is not None:
                reset = datetime.fromtimestamp(timestamp, BEIJING)
                reset_text = f"{reset:%Y-%m-%d %H:%M:%S}"
                seconds_left = (reset - read_at).total_seconds()
                countdown = duration(seconds_left) if seconds_left >= 0 else "已到重置时间"
            print(f"  {label}  {length}  |  已用 {used_text}  |  剩余 {remaining}")
            print(f"    重置时间（北京时间）  {reset_text}  |  距重置 {countdown}")


def main():
    try:
        result, read_at = asyncio.run(read_limits())
        show_limits(result, read_at)
    except ProbeError as error:
        print(f"查询失败  {error}", file=sys.stderr)
        return 1
    except OSError as error:
        print(f"查询进程无法启动（系统错误码 {error.errno}）", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
