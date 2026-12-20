#!/usr/bin/env bash
# Collect ELF dependencies from the same ABI as the compiler image.
set -euo pipefail
mkdir -p /runtime/{app,bin,etc/ssl/certs,tmp,state}
chmod 1777 /runtime/tmp
chown 1000:1000 /runtime/state
for service in gateway user notify excel_parse file db ai; do
  install -s build/svc_*/"${service}_service" /runtime/app/
done
cp -L /bin/bash /runtime/bin/bash
cp /etc/ssl/certs/ca-certificates.crt /runtime/etc/ssl/certs/
cp /etc/nsswitch.conf /runtime/etc/
cp --parents -L /lib/x86_64-linux-gnu/libnss_{dns,files}.so.2 /runtime
for exe in /runtime/app/* /bin/bash; do
  ldd "$exe"
done > /tmp/deps.txt
if grep 'not found' /tmp/deps.txt; then exit 1; fi
awk '{ for(i=1;i<=NF;i++) if ($i ~ /^\//) print $i }' /tmp/deps.txt | sort -u | xargs cp -L --parents -t /runtime
# CMake embeds these two absolute paths in the gateway and notification service.
mkdir -p "/runtime$PWD/svc_gatewayService" "/runtime$PWD/wwwroot" "/runtime$PWD/svc_notifyService"
cp -r wwwroot/dist "/runtime$PWD/wwwroot/"
cp svc_notifyService/verifyCodeMail.html "/runtime$PWD/svc_notifyService/"
cp svc_notifyService/verifyCodeMail.html /runtime/app/
test -s "/runtime$PWD/wwwroot/dist/index.html"
