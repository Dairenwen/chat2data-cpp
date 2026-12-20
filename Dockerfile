# Build for linux/amd64. Run ./scripts/prepare.sh first.
ARG SDK_IMAGE=crpi-l2mxiaa0yapq1c5e.cn-chengdu.personal.cr.aliyuncs.com/bite-dev-environment/dev-environment:1.0
FROM ${SDK_IMAGE} AS build
USER root
WORKDIR /home/dev/workspace
COPY .docker-input/libSource/ libSource/
WORKDIR /home/dev/workspace/chat2data-cpp/chat2data
COPY chat2data/ ./
ARG JOBS=2
RUN cmake -S . -B build -DBUILD_TESTING=OFF -DCMAKE_BUILD_TYPE=Release && cmake --build build -j "${JOBS}"
COPY scripts/pack.sh /pack.sh
RUN bash /pack.sh

FROM scratch
COPY --from=build /runtime/ /
USER 1000:1000
WORKDIR /state
ENV PATH=/app:/bin HOME=/state LANG=C.UTF-8
CMD ["gateway_service", "--flagfile=/app/service.flags"]
