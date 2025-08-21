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

#include "config.h"

#include "mdk-app-list-popup.h"

enum
{
  ACTIVATED,

  N_SIGNALS
};

static gulong signals[N_SIGNALS];

struct _MdkAppListPopup
{
  GtkPopover parent;

  GtkWidget *app_list;
  GListStore *app_entries;
  GtkFilterListModel *filter_model;

  GtkFilter *filter;

  char *search;
};

G_DEFINE_TYPE (MdkAppListPopup, mdk_app_list_popup, GTK_TYPE_POPOVER)

static void
mdk_app_list_popup_dispose (GObject *object)
{
  MdkAppListPopup *app_list_popup = MDK_APP_LIST_POPUP (object);

  g_clear_pointer (&app_list_popup->search, g_free);

  gtk_widget_dispose_template (GTK_WIDGET (object), MDK_TYPE_APP_LIST_POPUP);

  G_OBJECT_CLASS (mdk_app_list_popup_parent_class)->dispose (object);
}

static void
setup_item (GtkSignalListItemFactory *factory,
            GtkListItem              *list_item,
            gpointer                  data)
{
  GtkWidget *box;
  GtkWidget *icon;
  GtkWidget *label;

  box = gtk_box_new (GTK_ORIENTATION_HORIZONTAL, 0);
  icon = gtk_image_new ();
  label = gtk_label_new (NULL);
  gtk_label_set_xalign (GTK_LABEL (label), 0.0);

  gtk_box_append (GTK_BOX (box), icon);
  gtk_box_append (GTK_BOX (box), label);

  gtk_list_item_set_child (list_item, box);
}

static void
bind_item (GtkSignalListItemFactory *factory,
           GtkListItem              *list_item,
           gpointer                  data)
{
  gpointer item;
  GtkWidget *box;
  GtkWidget *icon;
  GtkWidget *label;
  GValue value = G_VALUE_INIT;
  GAppInfo *app_info;

  item = gtk_list_item_get_item (list_item);

  box = gtk_list_item_get_child (list_item);
  icon = gtk_widget_get_first_child (box);
  label = gtk_widget_get_next_sibling (icon);

  app_info = G_APP_INFO (item);

  gtk_label_set_label (GTK_LABEL (label),
                       g_app_info_get_display_name (app_info));
  gtk_image_set_from_gicon (GTK_IMAGE (icon), g_app_info_get_icon (app_info));
  g_value_unset (&value);
}

static gboolean
filter_func (gpointer item,
             gpointer user_data)
{
  MdkAppListPopup *app_list_popup = MDK_APP_LIST_POPUP (user_data);
  GAppInfo *app_info = G_APP_INFO (item);
  const char *string = g_app_info_get_display_name (app_info);

  if (!app_list_popup->search)
    return TRUE;

  return !!strcasestr (string, app_list_popup->search);
}

static void
on_app_list_row_activated (GtkListView     *list_view,
                           unsigned int     position,
                           MdkAppListPopup *app_list_popup)
{
  GListModel *list_model = G_LIST_MODEL (gtk_list_view_get_model (list_view));
  GAppInfo *app_info = g_list_model_get_item (list_model, position);

  g_signal_emit (app_list_popup, signals[ACTIVATED], 0, app_info);
}

static void
mdk_app_list_popup_constructed (GObject *object)
{
  MdkAppListPopup *app_list_popup = MDK_APP_LIST_POPUP (object);
  g_autolist (GAppInfo) app_infos = NULL;
  g_autoptr (GtkListItemFactory) factory = NULL;
  GList *l;

  g_signal_connect (app_list_popup->app_list, "activate",
                    G_CALLBACK (on_app_list_row_activated),
                    app_list_popup);

  app_infos = g_app_info_get_all ();
  for (l = app_infos; l; l = l->next)
    {
      GAppInfo *app_info = G_APP_INFO (l->data);

      g_list_store_append (app_list_popup->app_entries, app_info);
    }

  app_list_popup->filter = GTK_FILTER (gtk_custom_filter_new (filter_func,
                                                              app_list_popup,
                                                              NULL));
  gtk_filter_list_model_set_filter (app_list_popup->filter_model,
                                    app_list_popup->filter);

  factory = gtk_signal_list_item_factory_new ();
  g_signal_connect (factory, "setup", G_CALLBACK (setup_item), app_list_popup);
  g_signal_connect (factory, "bind", G_CALLBACK (bind_item), app_list_popup);
  gtk_list_view_set_factory (GTK_LIST_VIEW (app_list_popup->app_list), factory);

  G_OBJECT_CLASS (mdk_app_list_popup_parent_class)->constructed (object);
}

static void
mdk_app_list_popup_class_init (MdkAppListPopupClass *klass)
{
  GObjectClass *object_class = G_OBJECT_CLASS (klass);
  GtkWidgetClass *widget_class = GTK_WIDGET_CLASS (klass);

  object_class->dispose = mdk_app_list_popup_dispose;
  object_class->constructed = mdk_app_list_popup_constructed;

  signals[ACTIVATED] = g_signal_new ("activated",
                                     G_TYPE_FROM_CLASS (klass),
                                     G_SIGNAL_RUN_LAST,
                                     0,
                                     NULL, NULL, NULL,
                                     G_TYPE_NONE, 1,
                                     G_TYPE_APP_INFO);

  gtk_widget_class_set_template_from_resource (widget_class,
                                               "/ui/mdk-app-list-popup.ui");
  gtk_widget_class_bind_template_child (widget_class, MdkAppListPopup,
                                        app_list);
  gtk_widget_class_bind_template_child (widget_class, MdkAppListPopup,
                                        filter_model);
  gtk_widget_class_bind_template_child (widget_class, MdkAppListPopup,
                                        app_entries);
}

static void
mdk_app_list_popup_init (MdkAppListPopup *app_list_popup)
{
  gtk_widget_init_template (GTK_WIDGET (app_list_popup));
}

void
mdk_app_list_popup_search (MdkAppListPopup *app_list_popup,
                           const char      *text)
{
  g_set_str (&app_list_popup->search, text);
  gtk_filter_changed (app_list_popup->filter, GTK_FILTER_CHANGE_DIFFERENT);
}
