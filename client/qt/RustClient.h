#pragma once
#include <QJsonObject>
#include <QJsonArray>
#include <QString>
#include <QByteArray>
#include <cstddef>
#include <cstdint>

extern "C" {
struct ClassroomClient;
struct CInputEvent {
    uint32_t kind;
    int32_t x;
    int32_t y;
    int32_t button;
    uint8_t pressed;
    int32_t dx;
    int32_t dy;
    int32_t key;
    int32_t modifiers;
    uint32_t native_virtual;
    uint32_t native_scan;
    char* source;
    char* stream_id;
    char* text;
};
struct CMediaEvent {
    uint8_t kind;
    uint8_t full;
    uint8_t visible;
    uint64_t epoch;
    uint64_t sequence;
    int32_t x;
    int32_t y;
    int32_t hot_x;
    int32_t hot_y;
    double scale;
    char* stream_id;
    char* source;
    char* screens_json;
    char* active_features_json;
    unsigned char* data;
    size_t length;
};
char* classroom_new(const char*, ClassroomClient**);
char* classroom_command(ClassroomClient*, const char*);
char* classroom_snapshot(ClassroomClient*);
char* classroom_events(ClassroomClient*);
void classroom_free(ClassroomClient*);
void classroom_string_free(char*);
char* classroom_send_binary(ClassroomClient*, const char*, const unsigned char*, size_t);
char* classroom_binary_next(ClassroomClient*, unsigned char**, size_t*);
void classroom_bytes_free(unsigned char*, size_t);
int32_t classroom_send_input(ClassroomClient*, const char* target, const char* stream_id,
    uint32_t kind, int32_t x, int32_t y, int32_t button, uint8_t pressed,
    int32_t dx, int32_t dy, int32_t key, int32_t modifiers,
    uint32_t native_virtual, uint32_t native_scan, const char* text);
int32_t classroom_next_input(ClassroomClient*, CInputEvent* out);
void classroom_input_free(CInputEvent* ev);
int32_t classroom_send_cursor(ClassroomClient*, const char* stream_id, uint8_t visible,
    int32_t x, int32_t y, int32_t hot_x, int32_t hot_y, double scale,
    const unsigned char* data, size_t length);
int32_t classroom_send_frame(ClassroomClient*, const char* stream_id,
    uint64_t epoch, uint64_t sequence, uint8_t full, const char* screens_json,
    const unsigned char* data, size_t length);
int32_t classroom_next_media(ClassroomClient*, CMediaEvent* out);
void classroom_media_free(CMediaEvent* ev);
}

class RustClient {
public:
    enum InputKind : unsigned int {
        InputMove = 1,
        InputButton = 2,
        InputWheel = 3,
        InputKey = 4,
        InputText = 5,
        InputReleaseAll = 6,
    };
    struct InputMessage {
        unsigned int kind = 0;
        int x = 0;
        int y = 0;
        int button = 0;
        bool pressed = false;
        int dx = 0;
        int dy = 0;
        int key = 0;
        int modifiers = 0;
        unsigned int nativeVirtual = 0;
        unsigned int nativeScan = 0;
        QString source;
        QString streamId;
        QString text;
    };
    struct MediaMessage {
        unsigned char kind = 0; // 1 = frame, 2 = cursor
        bool full = false;
        bool visible = false;
        quint64 epoch = 0;
        quint64 sequence = 0;
        int x = 0;
        int y = 0;
        int hotX = 0;
        int hotY = 0;
        double scale = 1.0;
        QString streamId;
        QString source;
        QJsonArray screens;
        QJsonArray activeFeatures;
        QByteArray data;
    };

    RustClient(const QString& role, const QString& deployment);
    ~RustClient();
    RustClient(const RustClient&) = delete;
    RustClient& operator=(const RustClient&) = delete;
    QJsonObject snapshot() const;
    QJsonArray events();
    bool command(const QJsonObject& command);
    bool sendBinary(const QJsonObject& command, const QByteArray& data);
    bool nextBinary(QJsonObject& event, QByteArray& data);
    bool sendInput(const QString& target, const QString& streamId, const InputMessage& input);
    bool nextInput(InputMessage& out);
    bool sendCursor(const QString& streamId, bool visible, int x, int y, int hotX, int hotY, double scale, const QByteArray& shape);
    bool sendFrame(const QString& streamId, quint64 epoch, quint64 sequence, bool full, const QJsonArray& screens, const QByteArray& data);
    bool nextMedia(MediaMessage& out);
    QString error() const { return m_error; }
    bool valid() const { return m_client != nullptr; }
private:
    QJsonObject parse(char* response) const;
    ClassroomClient* m_client = nullptr;
    mutable QString m_error;
};
