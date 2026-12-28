FROM golang:1.23-alpine AS builder
WORKDIR /src
COPY go.mod ./
RUN go mod tidy && go mod download
COPY . .
RUN CGO_ENABLED=0 GOOS=linux go build -ldflags="-s -w" -o /out/signaling .

FROM alpine:3.20
RUN apk add --no-cache ca-certificates tzdata wget
WORKDIR /app
COPY --from=builder /out/signaling /app/signaling
EXPOSE 8080
ENTRYPOINT ["/app/signaling"]
