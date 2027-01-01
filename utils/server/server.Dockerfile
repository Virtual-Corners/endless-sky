# Endless Sky server-mode image. Build from the repository root:
#   docker build -t endless-sky-server --build-arg BUILD_ID=$(git rev-parse HEAD) \
#     -f utils/server/server.Dockerfile .
#
# The build stage compiles the game, runs the server-mode tests, and writes the
# sprite manifest from the images. The runtime stage carries the binary, the
# game data, the default key profiles, and the manifest, but no images, sounds,
# or shaders.
FROM ubuntu:24.04 AS build
ENV DEBIAN_FRONTEND=noninteractive
RUN apt-get update && apt-get install -y --no-install-recommends \
	build-essential cmake ninja-build pkg-config git python3 bc \
	libsdl2-dev libpng-dev libjpeg-dev libavif-dev libglew-dev libgl-dev \
	libopenal-dev libmad0-dev libflac++-dev zlib1g-dev libminizip-dev uuid-dev \
	catch2 \
	&& rm -rf /var/lib/apt/lists/*
WORKDIR /src
# The server build ID; the sprite manifest is stamped with it.
ARG BUILD_ID
RUN test -n "$BUILD_ID" || (echo "Pass --build-arg BUILD_ID=<git commit>." >&2; exit 1)
ENV ES_SERVER_BUILD_ID=${BUILD_ID}
COPY . .
RUN cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release -DES_USE_VCPKG=OFF \
	&& ninja -C build \
	&& build/tests/endless-sky-tests \
	&& bash tests/server/run_server_tests.sh build/endless-sky . \
	&& mkdir -p /tmp/config \
	&& build/endless-sky --server --resources . --config /tmp/config --server-write-manifest /src/sprite-manifest.txt \
	&& build/endless-sky --server --resources . --config /tmp/config --server-check-manifest /src/sprite-manifest.txt

FROM ubuntu:24.04
ENV DEBIAN_FRONTEND=noninteractive
RUN apt-get update && apt-get install -y --no-install-recommends \
	libsdl2-2.0-0 libpng16-16t64 libjpeg-turbo8 libavif16 libglew2.2 libgl1 libopengl0 \
	libopenal1 libmad0 libflac++10 zlib1g libminizip1t64 libuuid1 \
	&& rm -rf /var/lib/apt/lists/* \
	&& useradd --system --create-home --home-dir /home/server server
COPY --from=build /src/build/endless-sky /opt/endless-sky/endless-sky
COPY --from=build /src/data /opt/endless-sky/data
COPY --from=build /src/controls /opt/endless-sky/controls
COPY --from=build /src/sprite-manifest.txt /opt/endless-sky/sprite-manifest.txt
COPY --from=build /src/credits.txt /src/license.txt /src/copyright /opt/endless-sky/
# The game requires these folders to exist; server mode never reads them.
RUN mkdir /opt/endless-sky/images /opt/endless-sky/sounds
# Fail the image build if any shared library is missing. Server mode never
# opens a window or an OpenGL context, but the binary still links them.
RUN ! ldd /opt/endless-sky/endless-sky | grep "not found"
USER server
WORKDIR /home/server
ENTRYPOINT ["/opt/endless-sky/endless-sky", "--server", "--resources", "/opt/endless-sky"]
