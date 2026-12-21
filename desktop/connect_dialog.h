#pragma once

#include "session.h"
#include <optional>
class QWidget;

namespace monitor {

struct Login {
    Profile profile;
    QByteArray secret;
};

std::optional<Login> askLogin(QWidget* parent, const Profile& profile, bool editing);
bool trustHost(QWidget* parent, const Profile& profile, const QString& fingerprint);

} // namespace monitor
