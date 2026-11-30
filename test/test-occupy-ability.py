import requests

# 设置服务器的 URL
url = "http://127.0.0.1:8080/api/cr/{}/occupation".format("20d3ff60-8520-442f-b228-3d4ab25477d2")

# 设置请求的参数
data = {
    "occupy_id": "9ef71d93-f575-4cdb-8e6b-ec30d3dfb72c", 
    "position": "localhost",
    "mode": "shared"
}

data1 = {
    "occupy_id": "9ef71d93-f575-4cdb-8e6b-ec30d3dfb72d", 
    "position": "localhost",
    "mode": "shared"
}

data2 = {
    "occupy_id": "9ef71d93-f575-4cdb-8e6b-ec30d3dfb72c", 
    "position": "localhost",
    "mode": "unique"
}

# 发送 POST 请求
response = requests.post(url, json=data)

# 打印响应内容
if response.status_code == 200:
    print("Success") 
else:
    print("Failed:", response.content)  
