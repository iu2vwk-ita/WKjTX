#ifndef WKJTX_HAMLIB_UPDATER_HPP
#define WKJTX_HAMLIB_UPDATER_HPP

class QNetworkAccessManager;
class QWidget;

namespace wkjtx {

// Download a newer WKjTX package, which includes the tested Hamlib build.
void startHamlibUpdate (QWidget * parent, QNetworkAccessManager * network);

} // namespace wkjtx

#endif
