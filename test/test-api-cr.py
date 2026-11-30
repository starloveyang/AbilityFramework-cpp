import requests
import json

# 能力CR示例
ability_cr = {
    "kind": "AtomAbility",
    "metadata": {
        "name": "MockAdd"
    },
    "spec": {
        "package": "add.example.org",
        "version": "0.1.0",
        "abilityName": "MockAdd.example.org",
        "position": "localhost",
    },
}

# API地址
url = "http://127.0.0.1:8080/api/cr" 

# 发送POST请求
response = requests.post(
    url,
    data=json.dumps(ability_cr),
    headers={"Content-Type": "application/json"}
)

# 打印结果
print("Status code:", response.status_code)
try:
    print("Response JSON:", response.json())
except Exception:
    print("Response Text:", response.text)