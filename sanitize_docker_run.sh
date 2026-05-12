#!/usr/bin/env bash

set -e

IMAGE_NAME="gemini_L2_orderbook_image"
CONTAINER_NAME="gemini_L2_orderbook_container"

echo "----------------------------------------"
echo " Building Docker Image"
echo "----------------------------------------"

#Build native architecture
#docker build -t $IMAGE_NAME .

#Build amd64
#docker buildx build --platform=linux/amd64 -t $IMAGE_NAME .

#Build arm64
#docker buildx build --platform=linux/arm64 -t gemini_L2_orderbook_image .

echo
echo "----------------------------------------"
echo " Running Container"
echo "----------------------------------------"

#Native run
#docker run --rm -it --name $CONTAINER_NAME $IMAGE_NAME

#amd64 run
#docker run --platform=linux/amd64 --rm -it --name $CONTAINER_NAME $IMAGE_NAME

#arm64 run
#docker run --platform=linux/arm64 --rm -it gemini_L2_orderbook_image

#Sanitizer build and run
#docker build -t gemini_asan .
docker build --no-cache -t gemini_asan .
docker run --rm -it gemini_asan /app/gemini_L2_orderbook


