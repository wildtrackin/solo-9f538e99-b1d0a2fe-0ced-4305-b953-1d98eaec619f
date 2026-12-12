# 多阶段构建：编译 C++ 求解库与 HTTP 服务
FROM debian:bookworm-slim AS build
RUN apt-get update \
 && apt-get install -y --no-install-recommends g++ make \
 && rm -rf /var/lib/apt/lists/*
WORKDIR /app
COPY include/ include/
COPY src/ src/
COPY Makefile .
RUN make -j"$(nproc)"

# 运行镜像：仅含服务与 CLI 二进制
FROM debian:bookworm-slim
WORKDIR /app
COPY --from=build /app/build/exposure-server /app/exposure-server
COPY --from=build /app/build/exposure-cli   /app/exposure-cli
ENV EXPOSURE_PORT=8080
EXPOSE 8080
# 求解器工作内存 < 200 KiB，满足相机控制器 8 MiB 预算
CMD ["/app/exposure-server"]
