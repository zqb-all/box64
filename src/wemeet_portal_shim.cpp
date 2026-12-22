// SPDX-License-Identifier: MIT
// Guest x86-64 Qt 5 shim. See wemeet_portal_shim.sh for the build command.
#include <QtCore/QCoreApplication>
#include <QtCore/QMutex>
#include <QtCore/QTimer>
#include <QtDBus/QtDBus>
#include <cstdio>
#include <dlfcn.h>

namespace {
template <class F> F original(const char *name) {
    auto f = reinterpret_cast<F>(dlsym(RTLD_NEXT, name));
    if (!f)
        qFatal("wemeet-portal: missing Qt5 symbol %s", name);
    return f;
}
void trace(const char *event, const QString &method) {
    if (qEnvironmentVariableIsSet("WEMEET_PORTAL_DEBUG"))
        fprintf(stderr, "wemeet-portal: %s %s\n", event, qPrintable(method));
}
const char desktop[] = "org.freedesktop.portal.Desktop";
const char root[] = "/org/freedesktop/portal/desktop";
const char request[] = "org.freedesktop.portal.Request";
class Request;
struct Selection {
    int status = -1;
    Request *waiting = nullptr;
};
struct Registry {
    QMutex lock;
    QHash<QString, Request *> paths;
    QHash<QString, QSharedPointer<Selection>> sessions;
};
Registry &registry() {
    static Registry *r = new Registry;
    return *r;
}

// State transitions are serialized even if the caller and receiver live on
// different threads. Deliveries are always queued on the original receiver.
class Request final : public QObject {
    Q_OBJECT
  public:
    QDBusConnection bus;
    QString path, method, session;
    QSharedPointer<Selection> selection;
    QDBusMessage deferred;
    bool attached = false, finished = false, retired = false;
    uint status = 2;
    QVariantMap results;
    Request(const QDBusConnection &b, const QString &p, const QString &m) : bus(b), path(p), method(m) {}

    bool subscribe() {
        // Use the signature overload to avoid recursively invoking our hook.
        return bus.connect(desktop, path, request, "Response", "ua{sv}", this,
                           SLOT(response(uint, QVariantMap)));
    }
    void retire() {
        if (retired)
            return;
        retired = true;
        registry().paths.remove(path);
        if (selection && selection->waiting == this)
            selection->waiting = nullptr;
        deleteLater();
    }
    void deliver() {
        if (!attached || !finished || retired)
            return;
        trace("deliver", method);
        emit ready(status, results);
        retire();
    }
    void dispatch() {
        // Run outside the registry lock. Only a successful selection reaches here.
        QMetaObject::invokeMethod(
            this,
            [this] {
                {
                    QMutexLocker guard(&registry().lock);
                    if (retired || finished)
                        return;
                }
                trace("dispatch", method);
                auto *watch = new QDBusPendingCallWatcher(bus.asyncCall(deferred), this);
                connect(watch, &QDBusPendingCallWatcher::finished, this, [this, watch] {
                    QDBusPendingReply<QDBusObjectPath> reply = *watch;
                    if (reply.isError() || reply.value().path() != path)
                        response(2, {});
                    watch->deleteLater();
                });
            },
            Qt::QueuedConnection);
    }
    void finish(uint code, const QVariantMap &values) {
        if (finished || retired)
            return;
        finished = true;
        status = code;
        results = values;
        trace(code == 0 ? "success" : "cancel/error", method);
        Request *start = nullptr;
        if (method == "SelectSources") {
            selection->status = code;
            start = selection->waiting;
            selection->waiting = nullptr;
        }
        deliver();
        if (start) {
            if (code == 0)
                start->dispatch();
            else
                start->finish(code, {});
        }
    }
  signals:
    void ready(uint code, QVariantMap values);
  public slots:
    void response(uint code, QVariantMap values) {
        QMutexLocker guard(&registry().lock);
        finish(code, values);
    }
};

QString predictedPath(const QDBusConnection &bus, const QDBusMessage &msg) {
    auto args = msg.arguments();
    if (args.isEmpty())
        return {};
    QString token = args.last().toMap().value("handle_token").toString();
    if (!token.startsWith("wemeet") || token.size() <= 6)
        return {};
    for (auto c : token.mid(6))
        if (c < '0' || c > '9')
            return {};
    return QString(root) + "/request/" + bus.baseService().mid(1).replace('.', '_') + "/" + token;
}
} // namespace

QDBusMessage QDBusConnection::call(const QDBusMessage &msg, QDBus::CallMode mode, int timeout) const {
    using Fn = QDBusMessage (*)(const QDBusConnection *, const QDBusMessage &, QDBus::CallMode, int);
    static auto real = original<Fn>("_ZNK15QDBusConnection4callERK12QDBusMessageN5QDBus8CallModeEi");
    auto pass = [&] { return real(this, msg, mode, timeout); };
    if (msg.service() != desktop || !QCoreApplication::instance())
        return pass();
    auto &r = registry();
    if (msg.interface() == "org.freedesktop.portal.Session" && msg.member() == "Close") {
        QMutexLocker guard(&r.lock);
        r.sessions.remove(msg.path());
        for (auto *p : r.paths.values())
            if (p->session == msg.path())
                p->retire();
    }
    QString method = msg.member();
    if (msg.path() != root || msg.interface() != "org.freedesktop.portal.ScreenCast" ||
        (method != "CreateSession" && method != "SelectSources" && method != "Start"))
        return pass();
    QString path = predictedPath(*this, msg);
    if (path.isEmpty()) {
        trace("unrecognized token", method);
        return pass();
    }
    auto *p = new Request(*this, path, method);
    if (!p->subscribe()) {
        delete p;
        trace("subscribe failed", method);
        return pass();
    }
    trace("subscribed", method);
    p->moveToThread(QCoreApplication::instance()->thread());
    {
        QMutexLocker guard(&r.lock);
        if (r.paths.contains(path)) {
            p->deleteLater();
            guard.unlock();
            return pass();
        }
        r.paths.insert(path, p);
        if (method != "CreateSession")
            p->session = msg.arguments().first().value<QDBusObjectPath>().path();
        // Fail closed for abandoned requests. This is not a delivery delay.
        QTimer::singleShot(300000, p, [p] {
            QMutexLocker guard(&registry().lock);
            p->finish(2, {});
            p->retire();
        });
        if (method == "SelectSources") {
            p->selection = QSharedPointer<Selection>::create();
            r.sessions.insert(p->session, p->selection);
            // A caller can abandon a successful selection without Start/Close.
            QTimer::singleShot(300000, QCoreApplication::instance(),
                               [key = p->session, state = p->selection.toWeakRef()] {
                                   QMutexLocker guard(&registry().lock);
                                   if (registry().sessions.value(key) == state.toStrongRef())
                                       registry().sessions.remove(key);
                               });
        } else if (method == "Start") {
            p->selection = r.sessions.take(p->session);
            if (p->selection && p->selection->status != 0) {
                // Only acknowledge the request path. The actual streams and FD
                // must come from the portal after the user's selection.
                if (p->selection->status < 0) {
                    trace("queued", method);
                    p->deferred = msg;
                    p->selection->waiting = p;
                } else
                    p->finish(p->selection->status, {});
                return msg.createReply(QVariant::fromValue(QDBusObjectPath(path)));
            }
        }
    }
    auto reply = pass();
    QMutexLocker guard(&r.lock);
    if (r.paths.value(path) == p) {
        if (reply.type() != QDBusMessage::ReplyMessage || reply.arguments().isEmpty()) {
            p->finish(2, {});
            p->retire();
        } else {
            auto actual = reply.arguments().first().value<QDBusObjectPath>().path();
            if (actual != path) {
                trace("unexpected handle", method);
                p->finish(2, {});
                p->retire();
            }
        }
    }
    return reply;
}

bool QDBusConnection::connect(const QString &service, const QString &path, const QString &interface,
                              const QString &name, QObject *receiver, const char *slot) {
    using Fn = bool (*)(QDBusConnection *, const QString &, const QString &, const QString &, const QString &,
                        QObject *, const char *);
    static auto real = original<Fn>("_ZN15QDBusConnection7connectERK7QStringS2_S2_S2_P7QObjectPKc");
    if (service == desktop && interface == request && name == "Response" && receiver && slot) {
        auto &r = registry();
        QMutexLocker guard(&r.lock);
        auto *p = r.paths.value(path);
        if (p && !p->attached && p->bus.name() == this->name()) {
            auto normalized = QByteArray(slot).replace("quint32", "uint");
            if (QObject::connect(p, SIGNAL(ready(uint, QVariantMap)), receiver, normalized.constData(),
                                 Qt::QueuedConnection)) {
                trace("attached", p->method);
                p->attached = true;
                p->deliver();
                return true;
            }
            trace("slot mismatch", p->method);
        }
    }
    return real(this, service, path, interface, name, receiver, slot);
}
#include "wemeet_portal_shim.moc"
