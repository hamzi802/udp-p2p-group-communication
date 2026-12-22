
# FROM ubuntu:24.04

# ENV DEBIAN_FRONTEND=noninteractive

# # Install build tools and external dependencies
# RUN apt-get update && apt-get install -y --no-install-recommends \
#     build-essential \
#     cmake \
#     libssl-dev \
#     ca-certificates \
#     && rm -rf /var/lib/apt/lists/*

# WORKDIR /app

# # Copy project source into the container
# COPY . .

# # Configure the project
# RUN cmake -S . -B build \
#     -DCMAKE_BUILD_TYPE=Release \
#     -DBUILD_TESTING=ON \
#     -DBUILD_PEER_QT=OFF

# # Compile all applications, libraries, and tests
# RUN cmake --build build --parallel

# # Execute the test suite
# RUN ctest --test-dir build --output-on-failure

# # Run tests again whenever the container starts
# CMD ["ctest", "--test-dir", "build", "--output-on-failure"]
# ENTRYPOINT ["/app/build/apps/peer/peer"]


FROM ubuntu:24.04

ENV DEBIAN_FRONTEND=noninteractive

# Build dependencies and Python runtime for the browser GUI
RUN apt-get update && apt-get install -y --no-install-recommends \
    build-essential \
    cmake \
    libssl-dev \
    ca-certificates \
    python3 \
    iproute2 \
    && rm -rf /var/lib/apt/lists/*

WORKDIR /app

COPY . .

# Configure the project
RUN cmake -S . -B build \
    -DCMAKE_BUILD_TYPE=Release \
    -DBUILD_TESTING=ON \
    -DBUILD_PEER_QT=OFF

# Compile applications, libraries, and tests
RUN cmake --build build --parallel

# Run tests during image creation
RUN ctest --test-dir build --output-on-failure

# Make the entrypoint executable
RUN chmod +x /app/docker-entrypoint.sh

# Browser GUI port
EXPOSE 6080/tcp

ENTRYPOINT ["/app/docker-entrypoint.sh"]