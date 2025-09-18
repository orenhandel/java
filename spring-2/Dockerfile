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

ENV JAVA_OPTS="-XX:+UseG1GC -Xms128m -Xmx512m -XX:+ExitOnOutOfMemoryError -XX:+HeapDumpOnOutOfMemoryError -XX:HeapDumpPath=/tmp"

EXPOSE 8080
ENTRYPOINT ["sh","-c","exec java $JAVA_OPTS -jar app.jar"]

# Build and deployment commands:
# mvn -q -DskipTests package
# docker build -t ghcr.io/scaleops-sh/team-test-charts/scaleops:oren-spring-webapp .
# docker push ghcr.io/scaleops-sh/team-test-charts/scaleops:oren-spring-webapp
