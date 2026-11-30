#include "util/RedisHelper.hpp"
#include <glog/logging.h>

RedisHelper::RedisHelper()
    : context(nullptr) {}

RedisHelper::~RedisHelper() {
    disconnect();
}

int RedisHelper::connect(const std::string& host, int port) {
    std::lock_guard _lk(mutex_);
    context = redisConnect(host.c_str(), port);
    if (context == nullptr || context->err) {
        LOG(ERROR) << "redis connect failed: localhost:" << port;
        if (context) {
            LOG(ERROR) << "Error connecting to redis: " << context->errstr;
            redisFree(context);
        }
        else { LOG(ERROR) << "Can't allocate redis context"; }
        context = nullptr;
        return 1;
    }
    LOG(INFO) << "redis connect success: localhost:" << port;
    return 0;
}

void RedisHelper::disconnect() {
    if (context) {
        redisFree(context);
        context = nullptr;
    }
}

namespace {
std::string parse_id_from_key(const std::string& key) {
    std::regex uuid_pattern(
        R"([0-9a-fA-F]{8}-[0-9a-fA-F]{4}-[0-9a-fA-F]{4}-[0-9a-fA-F]{4}-[0-9a-fA-F]{12})"
    );
    std::smatch match;
    if (std::regex_search(key, match, uuid_pattern)) { return match.str(); }
    return "";
}
bool is_ability(const std::string& key) {
    return key.find("/ability/") != std::string::npos;
}
bool is_device(const std::string& key) {
    return key.find("/device/") != std::string::npos;
}
} // namespace
int RedisHelper::set(const std::string& key, const std::string& value) {
    if (context == nullptr) {
        LOG(ERROR) << "Error: redis context is null" << std::endl;
        return 1;
    }
    std::string id_str = parse_id_from_key(key);
    std::string lock_key;
    if (is_ability(key)) lock_key = "/ability/" + id_str + "/lock/basic";
    if (is_device(key)) lock_key = "/device/" + id_str + "/lock/basic";
    if (acquire_lock(lock_key, 10000, 5, 100)) {
        std::unique_lock lock(mutex_);
        redisReply* reply
            = (redisReply*)redisCommand(context, "SET %s %s", key.c_str(), value.c_str());
        if (reply == nullptr) { LOG(ERROR) << "Error: " << context->errstr << std::endl; }
        freeReplyObject(reply);
    }
    release_lock(lock_key);
    return 0;
}

int RedisHelper::sadd(const std::string& key, const std::string& value) {
    if (context == nullptr) {
        LOG(ERROR) << "Error: redis context is null";
        return 1;
    }
    std::unique_lock lock(mutex_);
    std::string id_str = parse_id_from_key(key);
    std::string lock_key;
    if (is_ability(key)) lock_key = "/ability/" + id_str + "/lock/basic";
    if (is_device(key)) lock_key = "/device/" + id_str + "/lock/basic";
    if (acquire_lock(lock_key, 10000, 5, 100)) {
        redisReply* reply
            = (redisReply*)redisCommand(context, "SADD %s %s", key.c_str(), value.c_str());
        if (reply == nullptr) { LOG(ERROR) << "Error: " << context->errstr; }
        freeReplyObject(reply);
    }
    release_lock(lock_key);
    return 0;
}

std::string RedisHelper::get(const std::string& key) {
    if (context == nullptr) {
        LOG(ERROR) << "Error: redis context is null";
        return "";
    }
    redisReply* reply = [&, this]() {
        std::lock_guard lock(mutex_);
        return (redisReply*)redisCommand(context, "GET %s", key.c_str());
    }();
    if (reply == nullptr) {
        LOG(ERROR) << "Error: " << context->errstr;
        return "";
    }
    std::string value(reply->str, reply->len);
    if (value == "null") value = "";
    freeReplyObject(reply);
    return value;
}

// 获取redis中所有键
std::vector<std::string> RedisHelper::get_all_keys() {
    std::vector<std::string> keys;
    if (context == nullptr) {
        LOG(ERROR) << "Error: redis context is null";
        return keys;
    }
    redisReply* reply = [this]() {
        std::lock_guard lock(mutex_);
        return (redisReply*)redisCommand(context, "KEYS *");
    }();
    if (reply == nullptr) {
        LOG(ERROR) << "Error: " << context->errstr;
        return keys;
    }
    if (reply->type == REDIS_REPLY_ARRAY) {
        for (size_t i = 0; i < reply->elements; ++i) {
            keys.emplace_back(reply->element[i]->str);
        }
    }
    else { LOG(ERROR) << "Error: Unexpected reply type: " << reply->type; }
    freeReplyObject(reply);
    return keys;
}

std::set<uuids::uuid> RedisHelper::get_all_ability_id() {
    std::set<uuids::uuid> res;
    std::set<uuids::uuid> frameworks;
    if (context == nullptr) {
        LOG(ERROR) << "Error: redis context is null";
        return res;
    }
    if (!judge_key_exist("/frameworks")) return res;
    std::string frameworks_str = get("/frameworks");
    std::istringstream ss(frameworks_str);
    std::string uuid_str;
    while (std::getline(ss, uuid_str, ',')) {
        auto id = uuids::uuid::from_string(uuid_str);
        frameworks.insert(*id);
    }
    for (auto& id : frameworks) {
        if (!judge_key_exist("/framework/" + to_string(id) + "/abilities")) continue;
        std::string abilities_str = get("/framework/" + to_string(id) + "/abilities");
        nlohmann::json json_abilities = nlohmann::json::parse(abilities_str);
        for (auto& ability_id : json_abilities) {
            auto id_ = uuids::uuid::from_string(ability_id.get<std::string>());
            res.insert(*id_);
        }
    }
    return res;
}

std::set<uuids::uuid> RedisHelper::get_all_device_id() {
    std::set<uuids::uuid> res;
    std::set<uuids::uuid> frameworks;
    if (context == nullptr) {
        LOG(ERROR) << "Error: redis context is null";
        return res;
    }
    if (!judge_key_exist("/frameworks")) return res;
    std::string frameworks_str = get("/frameworks");
    std::istringstream ss(frameworks_str);
    std::string uuid_str;
    while (std::getline(ss, uuid_str, ',')) {
        auto id = uuids::uuid::from_string(uuid_str);
        frameworks.insert(*id);
    }
    for (auto& id : frameworks) {
        if (!judge_key_exist("/framework/" + to_string(id) + "/devices")) continue;
        std::string devices_str = get("/framework/" + to_string(id) + "/devices");
        nlohmann::json json_devices = nlohmann::json::parse(devices_str);
        for (auto& device_id : json_devices) {
            auto id_ = uuids::uuid::from_string(device_id.get<std::string>());
            res.insert(*id_);
        }
    }
    return res;
}

// 删除单个键
void RedisHelper::remove(const std::string& key) {
    if (context == nullptr) {
        LOG(ERROR) << "Error: redis context is null";
        return;
    }
    std::lock_guard lock(mutex_);
    std::string id_str = parse_id_from_key(key);
    std::string lock_key;
    if (is_ability(key)) lock_key = "/ability/" + id_str + "/lock/basic";
    if (is_device(key)) lock_key = "/device/" + id_str + "/lock/basic";
    if (acquire_lock(lock_key, 10000, 5, 100)) {
        redisReply* reply = (redisReply*)redisCommand(context, "DEL %s", key.c_str());
        if (reply == nullptr) { LOG(ERROR) << "Error: " << context->errstr << std::endl; }
        freeReplyObject(reply);
    }
    release_lock(lock_key);
}

// 判断某个键是否存在
bool RedisHelper::judge_key_exist(const std::string& key) {
    if (context == nullptr) {
        LOG(ERROR) << "Error: redis context is null";
        return false;
    }
    redisReply* reply = nullptr;
    {
        std::lock_guard lock(mutex_);
        reply = (redisReply*)redisCommand(context, "EXISTS %s", key.c_str());
    }
    if (reply == nullptr) { LOG(ERROR) << "Error: " << context->errstr << std::endl; }
    bool exists = (reply->type == REDIS_REPLY_INTEGER && reply->integer > 0);
    freeReplyObject(reply);
    return exists;
}

// 获取分布式锁
bool RedisHelper::acquire_lock(
    const std::string& lock_key, int timeout_ms, int max_retries, int retry_interval_ms
) {
    if (context == nullptr) {
        LOG(ERROR) << "Error: redis context is null";
        return false;
    }
    if (lock_key.empty()) return true;
    int retries = 0;
    while (retries < max_retries) {
        redisReply* reply = [&, this]() {
            std::lock_guard _lk(mutex_);
            return (redisReply*)redisCommand(
                context, "SET %s %s NX PX %d", lock_key.c_str(), "lock", timeout_ms
            );
        }();

        if (reply == nullptr) {
            LOG(ERROR) << "acquiring lock: " << lock_key << "failed";
            return false;
        }
        bool success = (reply->type == REDIS_REPLY_STATUS && strcmp(reply->str, "OK") == 0);
        freeReplyObject(reply);
        if (success) {
            // LOG(INFO) << "acquire lock: " << lock_key << " success";
            return true;
        }
        else {
            LOG(ERROR) << "Failed to acquire lock: " << lock_key << " retrying...";
            // 等待重试
            std::this_thread::sleep_for(std::chrono::milliseconds(retry_interval_ms));
            retries++;
        }
    }
    LOG(ERROR) << "Failed to acquire lock: " << lock_key << " after " << max_retries << " retries.";
    return false;
}

// 释放锁
void RedisHelper::release_lock(const std::string& lock_key) {
    if (context == nullptr) {
        LOG(ERROR) << "Error: redis context is null";
        return;
    }
    if (lock_key.empty()) return;
    std::lock_guard _lk(mutex_);
    redisReply* reply = (redisReply*)redisCommand(context, "DEL %s", lock_key.c_str());
    if (!reply) LOG(ERROR) << "relase lock: " << lock_key << " failed";
    if (reply) { freeReplyObject(reply); };
    return;
}
