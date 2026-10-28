FROM node:18-alpine

WORKDIR /app

# 先装依赖（利用缓存层）
COPY package.json package-lock.json ./
RUN npm install --omit=dev

# 拷贝源码
COPY . .

# 容器版配置：连 compose 网络内的 mysql/redis（覆盖裸跑版）
COPY config.docker.json config.json

EXPOSE 50051

CMD ["node", "server.js"]
