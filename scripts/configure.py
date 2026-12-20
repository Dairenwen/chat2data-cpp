#!/usr/bin/env python3
"""Create private gflags files once. Never evaluate a config as shell code."""
import argparse
import json
import os
from pathlib import Path
import re
import secrets
import tempfile

ROOT = Path(__file__).resolve().parents[1]
APP = ROOT / "chat2data"
TEMPLATES = ROOT / "config/templates"
SERVICES = ("gateway", "user", "notify", "excel", "file", "db", "ai")


def read_flags(path):
    flags = {}
    for n, line in enumerate(path.read_text().splitlines(), 1):
        if not line.strip() or line.lstrip().startswith("#"):
            continue
        match = re.fullmatch(r"--(\w+)=(.*)", line)
        if not match or match[1] in flags:
            raise SystemExit(f"{path}:{n} 配置格式错误或键重复")
        flags[match[1]] = match[2]
    return flags


def check_keys(directory):
    for name in SERVICES:
        expected = set(read_flags(TEMPLATES / f"{name}.flags"))
        if (APP / "CMakeLists.txt").is_file():
            source = next(APP.glob(f"svc_{name}*Service/**/main.cpp")).read_text()
            if name == "db":
                source += (APP / "svc_dbService/dbDriver/databaseFlags.cpp").read_text()
            expected = set(re.findall(r"^DEFINE_(?!validator)\w+\((\w+),", source, re.M))
        flags = read_flags(directory / f"{name}.flags")
        diff = expected ^ flags.keys()
        if diff:
            raise SystemExit(f"{name} 配置项与程序不一致：{sorted(diff)}")


def initialize(directory, local):
    if directory.exists():
        raise SystemExit(f"{directory} 已存在，保留原配置。使用 --check 检查。")
    check_keys(TEMPLATES)
    os.umask(0o077)
    with tempfile.TemporaryDirectory(dir=directory.parent) as tmp:
        dest = Path(tmp)
        values = dict(MYSQL_USER="root" if local else "chat2data",
                      MYSQL_PASSWORD="" if local else secrets.token_hex(24),
                      REDIS_PASSWORD="" if local else secrets.token_hex(24),
                      SMTP_USERNAME="", SMTP_PASSWORD="",
                      MAIL_TEMPLATE="../../svc_notifyService/verifyCodeMail.html" if local else "/app/verifyCodeMail.html",
                      MODEL_FILE="../../ai-models.json" if local else "/app/ai-models.json")
        if not local:
            # The vendor containers run as other UIDs. Only individually mounted files
            # are readable inside them. The host parent directory remains mode 0700.
            files = {"mysql-database": "chat2data", "mysql-user": values["MYSQL_USER"],
                     "mysql-root-host": "localhost", "mysql-root": secrets.token_hex(24),
                     "mysql-password": values["MYSQL_PASSWORD"],
                     "mysql-client.cnf": "[client]\nuser=chat2data\npassword=" + values["MYSQL_PASSWORD"],
                     "redis.conf": "appendonly yes\nrequirepass " + values["REDIS_PASSWORD"]}
            for filename, content in files.items():
                path = dest / filename
                path.write_text(content + "\n")
                path.chmod(0o644)
            example = json.loads((APP / "svc_aiService/ai-models.example.json").read_text())
            ollama = next(m for m in example["models"] if m["model"]["protocol"] == "ollama")
            (dest / "ai-models.json").write_text(json.dumps({"models": [ollama]}, ensure_ascii=False, indent=2) + "\n")
        for name in SERVICES:
            flags = read_flags(TEMPLATES / f"{name}.flags")
            values["ADDRESS"] = "" if local else name + ":" + flags[name + "_port"]
            lines = [f"--{key}=" + re.sub(r"@(\w+)@", lambda m: values[m[1]], value)
                     for key, value in flags.items()]
            (dest / f"{name}.flags").write_text("\n".join(lines) + "\n")
        if local:
            for service, prefix in (("user", ("--mysql_", "--redis_")), ("db", ("--db_mysql_",))):
                lines = (dest / f"{service}.flags").read_text().splitlines()
                test = [s for s in lines if s.startswith(prefix) and not s.startswith(
                    ("--mysql_pool_size=", "--mysql_charset=", "--redis_pool_size=", "--redis_db="))]
                (dest / f"test-{service}.flags").write_text("\n".join(test) + "\n")
        if not local and os.getuid() != 1000:
            # Bind mounts are read by UID 1000. Host access is restricted by the parent.
            for path in dest.iterdir():
                path.chmod(0o644)
        dest.rename(directory)
    print(f"已创建 {directory}。请填写 notify.flags 和模型配置。")


def check(directory, local):
    check_keys(directory)
    configs = {s: read_flags(directory / f"{s}.flags") for s in SERVICES}
    if not configs["notify"]["smtp_username"] or not configs["notify"]["smtp_password"]:
        raise SystemExit("请填写 notify.flags 中的 SMTP 账号和授权码。")
    if not local:
        if directory.stat().st_mode & 0o077:
            raise SystemExit(f"需要私有目录权限，请执行 chmod 700 {directory}")
        mysql = (directory / "mysql-password").read_text().strip()
        user = (directory / "mysql-user").read_text().strip()
        database = (directory / "mysql-database").read_text().strip()
        if not (directory / "mysql-root").read_text().strip() or not user or not database:
            raise SystemExit("MySQL 初始化配置不完整")
        redis = next((s[12:] for s in (directory / "redis.conf").read_text().splitlines()
                      if s.startswith("requirepass ")), "")
        if not mysql or not redis or "password=" + mysql not in (directory / "mysql-client.cnf").read_text().splitlines():
            raise SystemExit("中间件凭据为空或不一致")
        for name in ("user", "file", "ai", "db"):
            flags = configs[name]
            prefix = "db_" if name == "db" else ""
            if (flags[prefix + "mysql_user"] != user or flags[prefix + "mysql_database"] != database or
                    flags[prefix + "mysql_password"] != mysql or
                    (name != "db" and flags["redis_password"] != redis)):
                raise SystemExit(f"{name}.flags 与中间件凭据不一致")
    model_file = (APP / "build/svc_aiService" / configs["ai"]["ai_model_config"]
                  if local else directory / "ai-models.json")
    models = json.loads(model_file.resolve().read_text())["models"]
    if not models or any(m.get("apiKey", "").startswith("REPLACE_") for m in models):
        raise SystemExit("请配置可用模型并删除示例占位符")
    print("七个服务的配置检查通过。")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--local", action="store_true", help="生成开发容器配置")
    parser.add_argument("--check", action="store_true", help="只检查已有配置")
    args = parser.parse_args()
    target = ROOT / "config" / ("local" if args.local else "docker")
    try:
        (check if args.check else initialize)(target, args.local)
    except (OSError, KeyError, ValueError) as error:
        raise SystemExit(f"配置读取失败：{error}") from None
