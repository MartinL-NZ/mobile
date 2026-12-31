/***************************************************************************
 *                                                                         *
 *   This program is free software; you can redistribute it and/or modify  *
 *   it under the terms of the GNU General Public License as published by  *
 *   the Free Software Foundation; either version 2 of the License, or     *
 *   (at your option) any later version.                                   *
 *                                                                         *
 ***************************************************************************/

#ifndef OFFLINEMAPPOLICY_H
#define OFFLINEMAPPOLICY_H

#include <QString>
#include <QUrl>

/**
 * Knows which online maps may be kept and downloaded for offline use.
 *
 * - allowed: terms of the provider permit it, within its limits
 * - forbidden: terms of the provider prohibit it, the user can not change that
 * - everything else needs approval: the user has to confirm to have a permission from the provider
 *
 * Maps are identified by the host of their address. All functions are thread-safe.
 */
class OfflineMapPolicy
{
  public:
    enum class Permission
    {
      Allowed,
      Forbidden,
      NeedsApproval
    };

    struct Rule
    {
      Permission permission = Permission::NeedsApproval;
      int maxTiles = 10000; //!< In one download, to not overload the servers
      double maxBytes = 0; //!< In one download, 0 if not limited
      int parallelRequests = 4;
    };

    //! Returns lower case host of \a url, which can contain placeholders, e.g. {z}
    static QString host( const QString &url );

    static Rule rule( const QString &host );

    //! Returns whether the user confirmed to have a permission for the maps from \a host
    static bool isApproved( const QString &host );

    /**
     * Stores or removes the confirmation of the user for maps from \a host.
     * Removes also the confirmation for all hosts added by approveTileHost().
     */
    static void setApproved( const QString &host, bool approved );

    //! Extends confirmation for \a host to \a tileHost, services can have tiles on a different host than their description
    static void approveTileHost( const QString &host, const QString &tileHost );

    //! Returns whether maps from \a host can be used offline: either allowed, or approved by the user
    static bool isOfflineUseAllowed( const QString &host );
};

#endif // OFFLINEMAPPOLICY_H
