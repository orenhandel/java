# Multi-stage build for ScaleOps JMX monitoring with LD_PRELOAD
# Stage 1: Build the ScaleOps LD_PRELOAD library for Linux (using glibc for compatibility)
FROM ubuntu:22.04 AS builder

# Install build tools and file command
RUN apt-get update && apt-get install -y gcc libc6-dev make file && rm -rf /var/lib/apt/lists/*

# Set working directory
WORKDIR /build

# Copy source code for the ScaleOps library
COPY preload_2.c .
COPY Makefile .

# Build the library for Linux
RUN make clean && make

# Verify the build result
RUN file libscaleops_javaopts.so && \
    echo "Build successful: ScaleOps LD_PRELOAD library compiled for Linux"

# Stage 2: Create the final runtime image
FROM curlimages/curl:8.10.1

# Switch to root for setup
USER root

# Create directories (matching the expected init container paths)
RUN mkdir -p /opt/jmx-exporter

# Copy the JMX Prometheus JavaAgent JAR
COPY jmx_prometheus_javaagent-0.20.0.jar /opt/jmx-exporter/jmx_prometheus_javaagent.jar

# Copy the compiled ScaleOps LD_PRELOAD library from build stage
COPY --from=builder /build/libscaleops_javaopts.so /opt/jmx-exporter/libscaleops_javaopts.so

# Set proper permissions
RUN chmod 644 /opt/jmx-exporter/jmx_prometheus_javaagent.jar && \
    chmod 755 /opt/jmx-exporter/libscaleops_javaopts.so

# Install file command for verification and verify the library is properly compiled for Linux  
RUN apk add --no-cache file && \
    file /opt/jmx-exporter/libscaleops_javaopts.so && \
    echo "Library dependencies:" && \
    ldd /opt/jmx-exporter/libscaleops_javaopts.so || echo "ldd not available, but library should work with glibc systems"

# Switch back to curl user for security
USER curl

# Set working directory
WORKDIR /opt/jmx-exporter

# Environment variables for easy usage
ENV SCALEOPS_LIBRARY_PATH=/opt/jmx-exporter/libscaleops_javaopts.so
ENV JMX_AGENT_PATH=/opt/jmx-exporter/jmx_prometheus_javaagent.jar

# Default command with usage information
CMD ["sh", "-c", "\
echo '=== ScaleOps JMX Monitoring Container ==='; \
echo ''; \
echo 'Files available:'; \
echo '  JMX Agent JAR: /opt/jmx-exporter/jmx_prometheus_javaagent.jar'; \
echo '  ScaleOps Library: /opt/jmx-exporter/libscaleops_javaopts.so'; \
echo ''; \
echo 'Library info:'; \
file /opt/jmx-exporter/libscaleops_javaopts.so; \
echo ''; \
echo 'Usage:'; \
echo ''; \
echo '1. Set environment variables:'; \
echo '   export LD_PRELOAD=/opt/jmx-exporter/libscaleops_javaopts.so'; \
echo '   export SCALEOPS_JAVA_OPTS=\"-Xmx2g -javaagent:/opt/jmx-exporter/jmx_prometheus_javaagent.jar=8080:config.yaml\"'; \
echo ''; \
echo '2. Run your Java application:'; \
echo '   java -jar your-app.jar'; \
echo ''; \
echo '3. The ScaleOps library will:'; \
echo '   - Override conflicting JVM options (Xmx, Xms, etc.)'; \
echo '   - Remove other JMX prometheus agents'; \
echo '   - Ensure SCALEOPS_JAVA_OPTS options are applied'; \
echo ''; \
echo 'Example with conflicts:'; \
echo '   Original: java -Xmx1g -javaagent:old-jmx.jar -jar app.jar'; \
echo '   Result:   java -Xmx2g -javaagent:/opt/jmx-exporter/jmx_prometheus_javaagent.jar=8080:config.yaml -jar app.jar'; \
echo ''; \
echo 'Debug: Set SCALEOPS_JAVA_OPTS and run with LD_PRELOAD to see argument rewriting.'; \
"]