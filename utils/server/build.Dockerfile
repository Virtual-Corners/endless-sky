# Build environment for Endless Sky's headless server mode (Space Truckers fork).
# Uses Ubuntu's system libraries instead of vcpkg so a clean build needs no
# dependency compile step.
FROM ubuntu:24.04
ENV DEBIAN_FRONTEND=noninteractive
RUN apt-get update && apt-get install -y --no-install-recommends \
	build-essential cmake ninja-build ccache pkg-config git python3 python3-regex python3-debian bc \
	libsdl2-dev libpng-dev libjpeg-dev libavif-dev libglew-dev libgl-dev \
	libopenal-dev libmad0-dev libflac++-dev zlib1g-dev libminizip-dev uuid-dev \
	catch2 \
	&& rm -rf /var/lib/apt/lists/*
WORKDIR /src
