#ifndef WKJTX_URL_FORM_HPP
#define WKJTX_URL_FORM_HPP

#include <initializer_list>

#include <QByteArray>
#include <QPair>
#include <QString>
#include <QUrl>

namespace wkjtx {

inline QByteArray urlEncodedForm (std::initializer_list<QPair<QByteArray, QString>> fields)
{
    QByteArray form;
    for (auto const & field : fields) {
        if (!form.isEmpty ()) form += '&';
        form += QUrl::toPercentEncoding (QString::fromLatin1 (field.first));
        form += '=';
        form += QUrl::toPercentEncoding (field.second);
    }
    return form;
}

} // namespace wkjtx

#endif // WKJTX_URL_FORM_HPP
