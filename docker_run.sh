#!/usr/bin/env bash
set -e

IMAGE_NAME="gemini_l2_orderbook_image"
CONTAINER_NAME="gemini_l2_orderbook_container"

echo "----------------------------------------"
echo " Building Docker Image"
echo "----------------------------------------"

#Build native architecture
#docker build -t $IMAGE_NAME .

#Build arm64
#docker buildx build --platform=linux/arm64 -t $IMAGE_NAME .

#Build amd64 
#docker buildx build --platform=linux/amd64 -t $IMAGE_NAME --load .
# see build logs 
#docker buildx build --platform=linux/amd64 -t $IMAGE_NAME --load --progress=plain .

# Detect if buildx exists
if docker buildx version >/dev/null 2>&1; then
    echo "[INFO] Using docker buildx"
    docker buildx build -t $IMAGE_NAME --load .
else
    echo "[INFO] Using standard docker build"
    docker build -t $IMAGE_NAME .
fi

echo
echo "----------------------------------------"
echo " Running Container"
echo "----------------------------------------"

#arm64 run
#docker run --platform=linux/arm64 --rm -it --name $CONTAINER_NAME $IMAGE_NAME

#amd64 run 
#docker run --platform=linux/amd64 --rm -it --name $CONTAINER_NAME $IMAGE_NAME

#Native run
docker run --rm -it --name $CONTAINER_NAME $IMAGE_NAME