# ---- build stage ----
FROM maven:3.9.7-eclipse-temurin-17 AS build
WORKDIR /app
COPY pom.xml .
RUN mvn -q -e -DskipTests dependency:go-offline
COPY src ./src
RUN mvn -q -DskipTests package && cp target/*SNAPSHOT.jar /app/app.jar


# ---- runtime stage ----
FROM eclipse-temurin:17-jre
WORKDIR /opt/app
COPY --from=build /app/app.jar app.jar


ENV JAVA_OPTS="-XX:+UseG1GC -Xms128m -Xmx256m -XX:+ExitOnOutOfMemoryError -XX:+HeapDumpOnOutOfMemoryError -XX:HeapDumpPath=/tmp"
ENV ALLOC_MB=150
ENV SLEEP_SECONDS=180


EXPOSE 8080
ENTRYPOINT ["sh","-c","exec java $JAVA_OPTS -jar app.jar"]


# # Build jar
# mvn -q -DskipTests package


# # Build image (adjust registry)
# docker build -t ghcr.io/scaleops-sh/team-test-charts/scaleops:oren-spring-mem-demo .
# docker push ghcr.io/scaleops-sh/team-test-charts/scaleops:oren-spring-mem-demo


# # Deploy
# yaml=k8s/spring-mem-demo.yaml
# kubectl apply -f "$yaml"


# # Port-forward to check metrics
# kubectl -n monitoring port-forward svc/spring-mem-demo 8080:8080
# curl -s http://localhost:8080/actuator/prometheus | head -n 50