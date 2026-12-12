# 代理 libcef.dll 验证环境：Wine（跑 Windows DLL）+ MinGW（造 stub 与 harness）
#
# 构建：docker build -f verify/Dockerfile -t cef92-verify .
# 运行：docker run --rm -v "$PWD":/work cef92-verify all
#       （或 docker compose -f verify/compose.yml run --rm verify）

FROM debian:bookworm-slim

# x86 动态验证需要 wine32，因此要打开 i386 架构
RUN dpkg --add-architecture i386 \
 && apt-get update \
 && apt-get install -y --no-install-recommends \
      bash ca-certificates python3 binutils file \
      mingw-w64 \
      wine wine64 wine32:i386 \
 && rm -rf /var/lib/apt/lists/*

# 无图形界面也能跑控制台程序；屏蔽首次启动的提示音与 Gecko/Mono 安装提示
ENV WINEDEBUG=-all \
    WINEDLLOVERRIDES=mscoree,mshtml= \
    WINEARCH=win64

WORKDIR /work

# verify/run.sh 默认参数为 all
ENTRYPOINT ["bash", "verify/run.sh"]
CMD ["all"]
