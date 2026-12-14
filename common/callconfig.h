#pragma once
#include <QCoreApplication>
#include <QFile>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonArray>

// External deployment settings, separate from account/file storage configuration.
inline QJsonObject LoadCallConfig() {
  QString path = qEnvironmentVariable("QT_CHAT_CALL_CONFIG");
  const bool explicitPath = !path.isEmpty();
  if (path.isEmpty()) path = QCoreApplication::applicationDirPath() + "/call-config.json";
  QFile file(path);
  if (!file.exists()) {
    if (explicitPath) qFatal("QT_CHAT_CALL_CONFIG file is missing");
    return {};
  }
  if (file.size() > 64 * 1024 || !file.open(QIODevice::ReadOnly)) qFatal("Cannot read call-config.json");
  const auto doc = QJsonDocument::fromJson(file.readAll());
  if (!doc.isObject()) qFatal("Invalid call-config.json");
  const auto config = doc.object();
  if (config.contains("network") && !config.value("network").isObject()) qFatal("Invalid signaling network configuration");
  if (config.contains("iceServers") && !config.value("iceServers").isArray()) qFatal("Invalid ICE configuration");
  const auto servers = config.value("iceServers").toArray();
  if (servers.size() > 16) qFatal("Too many ICE servers");
  for (const auto& value : servers) {
    const auto server = value.toObject();
    const auto urls = server.value("urls").toArray();
    if (urls.isEmpty() || urls.size() > 8) qFatal("Invalid ICE server URLs");
    for (const auto& value : urls) {
      const auto url = value.toString();
      if (url.size() > 2048 || !(url.startsWith("stun:") || url.startsWith("stuns:") || url.startsWith("turn:") || url.startsWith("turns:"))) qFatal("Invalid ICE URL scheme");
    }
  }
  const auto network = config.value("network").toObject();
  for (const auto& key : {QStringLiteral("serverHost"), QStringLiteral("listenHost")})
    if (network.contains(key) && network.value(key).toString().trimmed().isEmpty()) qFatal("Empty signaling host");
  return config;
}
inline quint16 CallConfigPort(const QJsonObject& network, const char* key, quint16 fallback) {
  if (!network.contains(key)) return fallback;
  const int port = network.value(key).toInt();
  if (port < 1 || port > 65535) qFatal("Invalid call signaling port");
  return quint16(port);
}
