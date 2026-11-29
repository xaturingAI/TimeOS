/*
 * PROJECT:     TimeOS Task Manager
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     Services page: Linux and NT services (docs/design/dinit-init.md)
 */

#pragma once

extern HWND hServicesPage;

HWND CreateServicesPage(HWND hParent, HWND hLikePage);
void RefreshServicesPage(void);
