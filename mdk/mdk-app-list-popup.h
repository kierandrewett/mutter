/*
 * Copyright (C) 2025 Red Hat Inc.
 *
 * This library is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public
 * License as published by the Free Software Foundation; either
 * version 2 of the License, or (at your option) any later version.
 *
 * This library is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
 * Lesser General Public License for more details.
 *
 * You should have received a copy of the GNU Lesser General Public
 * License along with this library. If not, see <http://www.gnu.org/licenses/>.
 */

#pragma once

#include <gtk/gtk.h>

#define MDK_TYPE_APP_LIST_POPUP (mdk_app_list_popup_get_type ())
G_DECLARE_FINAL_TYPE (MdkAppListPopup, mdk_app_list_popup,
                      MDK, APP_LIST_POPUP, GtkPopover)

void mdk_app_list_popup_search (MdkAppListPopup *app_list_popup,
                                const char      *text);
