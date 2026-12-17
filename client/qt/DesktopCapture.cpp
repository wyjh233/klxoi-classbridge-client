#include "DesktopCapture.h"
#include "ScreenCodec.h"
#include <QDateTime>
#include <QGuiApplication>
#include <QScreen>
#include <QPainter>
#include <QDebug>
#include <QJsonObject>
#ifdef Q_OS_WIN
#include <qt_windows.h>
#include <d3d11.h>
#include <dxgi1_2.h>
#include <vector>
#include <algorithm>
#endif

struct DesktopCapture::Impl {
#ifdef Q_OS_WIN
    struct Output {
        ID3D11Device* device = nullptr;
        ID3D11DeviceContext* context = nullptr;
        IDXGIOutputDuplication* duplication = nullptr;
        ID3D11Texture2D* staging = nullptr;
        QRect desktop;
        QString name;
        QImage image;
        DXGI_MODE_ROTATION rotation = DXGI_MODE_ROTATION_IDENTITY;
        ~Output() { if (staging) staging->Release(); if (duplication) duplication->Release(); if (context) context->Release(); if (device) device->Release(); }
        bool update() {
            DXGI_OUTDUPL_FRAME_INFO info{}; IDXGIResource* resource = nullptr;
            const auto result = duplication->AcquireNextFrame(image.isNull() ? 100 : 0, &info, &resource);
            if (result == DXGI_ERROR_WAIT_TIMEOUT) return true;
            if (FAILED(result)) { qWarning().nospace() << "DXGI AcquireNextFrame failed: 0x" << Qt::hex << quint32(result); return false; }
            ID3D11Texture2D* texture = nullptr;
            const auto query = resource->QueryInterface(__uuidof(ID3D11Texture2D), reinterpret_cast<void**>(&texture)); resource->Release();
            if (FAILED(query)) { duplication->ReleaseFrame(); return false; }
            D3D11_TEXTURE2D_DESC description{}; texture->GetDesc(&description);
            if (!staging) {
                description.BindFlags = 0; description.MiscFlags = 0; description.CPUAccessFlags = D3D11_CPU_ACCESS_READ; description.Usage = D3D11_USAGE_STAGING;
                if (FAILED(device->CreateTexture2D(&description, nullptr, &staging))) { texture->Release(); duplication->ReleaseFrame(); return false; }
            }
            context->CopyResource(staging, texture); texture->Release();
            D3D11_MAPPED_SUBRESOURCE mapped{};
            if (FAILED(context->Map(staging, 0, D3D11_MAP_READ, 0, &mapped))) { duplication->ReleaseFrame(); return false; }
            QImage copy(reinterpret_cast<const uchar*>(mapped.pData), int(description.Width), int(description.Height), int(mapped.RowPitch), QImage::Format_RGB32);
            const bool first = image.isNull();
            image = copy.copy(); context->Unmap(staging, 0); duplication->ReleaseFrame();
            quint64 colored = 0, transparent = 0;
            for (int y = 0; y < image.height(); ++y) {
                auto* row = reinterpret_cast<QRgb*>(image.scanLine(y));
                for (int x = 0; x < image.width(); ++x) {
                    if (first) { if (row[x] & 0xffffffu) ++colored; if (!(row[x] & 0xff000000u)) ++transparent; }
                    row[x] |= 0xff000000u;
                }
            }
            if (first) qInfo() << "DXGI raw pixels" << "nonblack" << colored << "zero-alpha" << transparent;
            if (first) qInfo() << "DXGI first desktop image" << name << image.size() << "presentation" << info.LastPresentTime.QuadPart << "updates" << info.AccumulatedFrames;
            if (rotation == DXGI_MODE_ROTATION_ROTATE90) image = image.transformed(QTransform().rotate(90));
            else if (rotation == DXGI_MODE_ROTATION_ROTATE180) image = image.transformed(QTransform().rotate(180));
            else if (rotation == DXGI_MODE_ROTATION_ROTATE270) image = image.transformed(QTransform().rotate(270));
            return true;
        }
    };
    std::vector<std::unique_ptr<Output>> outputs;
    qint64 nextDxgiRetryMs = 0;
    int dxgiFailures = 0;
    QJsonArray fallbackScreens;
    void recordDxgiFailure(qint64 now) {
        outputs.clear();
        ++dxgiFailures;
        const qint64 delay = qMin<qint64>(5000, qint64(500) << qMin(dxgiFailures - 1, 3));
        nextDxgiRetryMs = now + delay;
    }
    bool initialize() {
        outputs.clear(); IDXGIFactory1* factory = nullptr;
        if (FAILED(CreateDXGIFactory1(__uuidof(IDXGIFactory1), reinterpret_cast<void**>(&factory)))) return false;
        for (UINT a = 0;; ++a) {
            IDXGIAdapter1* adapter = nullptr; if (factory->EnumAdapters1(a, &adapter) == DXGI_ERROR_NOT_FOUND) break;
            for (UINT o = 0;; ++o) {
                IDXGIOutput* output = nullptr; if (adapter->EnumOutputs(o, &output) == DXGI_ERROR_NOT_FOUND) break;
                DXGI_OUTPUT_DESC description{}; output->GetDesc(&description);
                if (!description.AttachedToDesktop) { output->Release(); continue; }
                auto item = std::make_unique<Output>();
                item->desktop = QRect(description.DesktopCoordinates.left, description.DesktopCoordinates.top,
                    description.DesktopCoordinates.right - description.DesktopCoordinates.left, description.DesktopCoordinates.bottom - description.DesktopCoordinates.top);
                item->rotation = description.Rotation; item->name = QString::fromWCharArray(description.DeviceName);
                const D3D_FEATURE_LEVEL levels[]{D3D_FEATURE_LEVEL_11_0, D3D_FEATURE_LEVEL_10_1, D3D_FEATURE_LEVEL_10_0};
                const auto created = D3D11CreateDevice(adapter, D3D_DRIVER_TYPE_UNKNOWN, nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT, levels, 3, D3D11_SDK_VERSION, &item->device, nullptr, &item->context);
                IDXGIOutput1* output1 = nullptr;
                if (SUCCEEDED(created) && SUCCEEDED(output->QueryInterface(__uuidof(IDXGIOutput1), reinterpret_cast<void**>(&output1)))) {
                    if (SUCCEEDED(output1->DuplicateOutput(item->device, &item->duplication))) outputs.push_back(std::move(item));
                    output1->Release();
                }
                output->Release();
            }
            adapter->Release();
        }
        factory->Release();
        const auto screens = QGuiApplication::screens();
        std::stable_sort(outputs.begin(), outputs.end(), [screens](const auto& a, const auto& b) {
            int ai = screens.size(), bi = screens.size();
            for (int i = 0; i < screens.size(); ++i) { if (screens[i]->name() == a->name) ai = i; if (screens[i]->name() == b->name) bi = i; }
            return ai < bi;
        });
        return !outputs.empty();
    }
#endif
};
namespace {
QImage captureViaQtScreens(int selected, QRect& bounds, QJsonArray& screensOut) {
    screensOut = QJsonArray{};
    const auto screens = QGuiApplication::screens();
    if (screens.isEmpty()) return {};
    for (auto* screen : screens) {
        const auto rect = screen->geometry();
        screensOut.append(QJsonObject{{"name", screen->name()}, {"x", rect.x()}, {"y", rect.y()}, {"width", rect.width()}, {"height", rect.height()}});
    }
    if (selected > 0 && selected <= screens.size()) {
        bounds = screens[selected - 1]->geometry();
        auto image = screens[selected - 1]->grabWindow(0).toImage();
        image.setDevicePixelRatio(1);
        return image.size() == bounds.size() ? image.convertToFormat(QImage::Format_RGB32) : image.scaled(bounds.size()).convertToFormat(QImage::Format_RGB32);
    }
    bounds = {};
    for (auto* screen : screens) bounds = bounds.united(screen->geometry());
    if (!bounds.isValid() || bounds.width() > ScreenCodec::MaxDimension || bounds.height() > ScreenCodec::MaxDimension || qint64(bounds.width()) * bounds.height() > 64 * 1024 * 1024) return {};
    QImage result(bounds.size(), QImage::Format_RGB32);
    result.fill(Qt::black);
    QPainter painter(&result);
    for (auto* screen : screens) painter.drawPixmap(screen->geometry().translated(-bounds.topLeft()), screen->grabWindow(0));
    return result;
}
}

DesktopCapture::DesktopCapture() : m_impl(std::make_unique<Impl>()) {}
DesktopCapture::~DesktopCapture() = default;
QImage DesktopCapture::capture(int selected, QRect& bounds) {
#ifdef Q_OS_WIN
    const qint64 now = QDateTime::currentMSecsSinceEpoch();
    if (m_impl->outputs.empty()) {
        if (now < m_impl->nextDxgiRetryMs || !m_impl->initialize()) {
            if (now >= m_impl->nextDxgiRetryMs) m_impl->recordDxgiFailure(now);
            return captureViaQtScreens(selected, bounds, m_impl->fallbackScreens);
        }
    }
    auto& outputs = m_impl->outputs;
    QList<Impl::Output*> chosen;
    if (selected > 0 && selected <= int(outputs.size())) chosen.append(outputs[size_t(selected - 1)].get());
    else for (const auto& output : outputs) chosen.append(output.get());
    bounds = {};
    for (auto* output : chosen) {
        if (!output->update()) {
            m_impl->recordDxgiFailure(now);
            return captureViaQtScreens(selected, bounds, m_impl->fallbackScreens);
        }
        if (output->image.isNull()) return {};
        bounds = bounds.united(output->desktop);
    }
    if (!bounds.isValid() || bounds.width() > ScreenCodec::MaxDimension || bounds.height() > ScreenCodec::MaxDimension || qint64(bounds.width()) * bounds.height() > 64 * 1024 * 1024) return {};
    QImage result(bounds.size(), QImage::Format_RGB32); result.fill(Qt::black); QPainter painter(&result);
    for (auto* output : chosen) if (!output->image.isNull()) painter.drawImage(output->desktop.translated(-bounds.topLeft()), output->image);
    m_impl->dxgiFailures = 0;
    m_impl->nextDxgiRetryMs = 0;
    m_impl->fallbackScreens = {};
    return result;
#else
    QJsonArray unusedScreens;
    return captureViaQtScreens(selected, bounds, unusedScreens);
#endif
}

QJsonArray DesktopCapture::screens() const {
    QJsonArray result;
#ifdef Q_OS_WIN
    if (m_impl->outputs.empty()) return m_impl->fallbackScreens;
    for (const auto& output : m_impl->outputs) {
        const auto rect = output->desktop;
        result.append(QJsonObject{{"name", output->name}, {"x", rect.x()}, {"y", rect.y()}, {"width", rect.width()}, {"height", rect.height()}});
    }
#else
    for (auto* screen : QGuiApplication::screens()) {
        const auto rect = screen->geometry();
        result.append(QJsonObject{{"name", screen->name()}, {"x", rect.x()}, {"y", rect.y()}, {"width", rect.width()}, {"height", rect.height()}});
    }
#endif
    return result;
}
