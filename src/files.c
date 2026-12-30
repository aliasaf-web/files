#include <adwaita.h>
#include <sys/stat.h>
#include <string.h>
#include <errno.h>

typedef struct {
    GtkWidget *page, *title, *view;
    GtkDirectoryList *dir;
    GtkMultiSelection *selection;
    GtkCustomFilter *filter;
    GtkCustomSorter *sort;
    GPtrArray *history;
    guint pos;
    char *query, *raw_query,*space;
    GHashTable *positions;
    GPtrArray *reselect;
} Tab;

static GtkWindow *window;
static GtkNotebook *tabs;
static GtkWidget *location, *search, *places, *status, *menu, *back, *forward, *side, *trash_bar, *empty_button;
static GtkWidget *grid_btn,*list_btn,*crumbs,*path_stack;
static AdwToastOverlay *overlay;
static GPtrArray *cut_files;
static void notice(const char *s) {
    AdwToast *t=adw_toast_new(s);
    adw_toast_set_timeout(t,3);
    adw_toast_overlay_add_toast(overlay,t);
}
static GVolumeMonitor *monitor;
static GKeyFile *prefs;
static char *config;
static gboolean hidden, list, testing, syncing;
static int order, jobs;
static GFile *current(Tab *t) { return gtk_directory_list_get_file(t->dir); }
static Tab *active(void) {
    GtkWidget *w = gtk_notebook_get_nth_page(tabs, gtk_notebook_get_current_page(tabs));
    return w ? g_object_get_data(G_OBJECT(w),"tab") : NULL;
}
static void sidebar(void);
static void command(const char *name);
static void refresh(void);
static void open_file(GFile *f);
static void new_tab(GFile *f);
static void update(Tab *t);
static void save(void) {
    if (testing) return;
    g_key_file_set_integer(prefs,"View","sort",order);
    g_key_file_set_boolean(prefs,"View","list",list);
    g_key_file_set_boolean(prefs,"View","hidden",hidden);
    g_key_file_save_to_file(prefs,config,NULL);
}
static void error_msg(const char *msg) {
    AdwDialog *d=adw_alert_dialog_new("Couldn’t complete operation",msg);
    adw_alert_dialog_add_response(ADW_ALERT_DIALOG(d),"ok","Close");
    adw_dialog_present(d,GTK_WIDGET(window));
}
static void report(GError *e) {
    if(e) { error_msg(e->message); g_error_free(e); }
}
static void margin(GtkWidget *w,int n) {
    gtk_widget_set_margin_start(w,n);
    gtk_widget_set_margin_end(w,n);
    gtk_widget_set_margin_top(w,n);
    gtk_widget_set_margin_bottom(w,n);
}
static GtkWidget *box(int vertical,int spacing) {
    return gtk_box_new(vertical?GTK_ORIENTATION_VERTICAL:GTK_ORIENTATION_HORIZONTAL,spacing);
}
static void add(GtkWidget *p,GtkWidget *w) { gtk_box_append(GTK_BOX(p),w); }
static void clicked(GtkButton *b,gpointer name) { command(name); }
static GtkWidget *button(const char *icon,const char *hint,const char *action) {
    GtkWidget *w=gtk_button_new_from_icon_name(icon);
    gtk_widget_set_tooltip_text(w,hint);
    gtk_widget_add_css_class(w,"flat");
    if(action) g_signal_connect(w,"clicked",G_CALLBACK(clicked),(gpointer)action);
    return w;
}
static gboolean folder(GFileInfo *i) {return g_file_info_get_file_type(i)==G_FILE_TYPE_DIRECTORY;}
static GFile *file_of(GFileInfo *i) {
    return G_FILE(g_file_info_get_attribute_object(i,"standard::file"));
}
static gboolean matches(gpointer item,gpointer data) {
    Tab *t=data;
    if(!hidden && g_file_info_get_is_hidden(item)) return FALSE;
    if(!t->query || !*t->query) return TRUE;
    g_autofree char *s=g_utf8_casefold(g_file_info_get_display_name(item),-1);
    return strstr(s,t->query)!=NULL;
}
static gint compare(gconstpointer a,gconstpointer b,gpointer data) {
    GFileInfo *x=(gpointer)a,*y=(gpointer)b;
    if(folder(x)!=folder(y)) return folder(y)-folder(x);
    if(order) {
        guint64 m=order==1?g_file_info_get_size(x):g_file_info_get_attribute_uint64(x,"time::modified");
        guint64 n=order==1?g_file_info_get_size(y):g_file_info_get_attribute_uint64(y,"time::modified");
        if(m!=n) return m<n?1:-1;
    }
    char *s=g_object_get_data(G_OBJECT(x),"sort-key"),*v=g_object_get_data(G_OBJECT(y),"sort-key");
    if(!s)g_object_set_data_full(G_OBJECT(x),"sort-key",s=g_utf8_collate_key_for_filename(g_file_info_get_display_name(x),-1),g_free);
    if(!v)g_object_set_data_full(G_OBJECT(y),"sort-key",v=g_utf8_collate_key_for_filename(g_file_info_get_display_name(y),-1),g_free);
    return strcmp(s,v);
}
static GPtrArray *selected(Tab *t) {
    GPtrArray *a=g_ptr_array_new_with_free_func(g_object_unref);
    g_autoptr(GtkBitset) set=gtk_selection_model_get_selection(GTK_SELECTION_MODEL(t->selection));
    GtkBitsetIter iter;
    guint k;
    for(gboolean ok=gtk_bitset_iter_init_first(&iter,set,&k);ok;ok=gtk_bitset_iter_next(&iter,&k))
        g_ptr_array_add(a,g_list_model_get_item(G_LIST_MODEL(t->selection),k));
    return a;
}
static void dim_one(GtkWidget *w) {
    GFile *f=g_object_get_data(G_OBJECT(w),"cell-file");
    if(f) gtk_widget_set_opacity(w,cut_files && g_ptr_array_find_with_equal_func(cut_files,f,(GEqualFunc)g_file_equal,NULL)?.45:1.);
    else for(GtkWidget *p=gtk_widget_get_first_child(w);p;p=gtk_widget_get_next_sibling(p)) dim_one(p);
}
static void dim_cut(void) {dim_one(GTK_WIDGET(tabs));}
static void summary(Tab *t) {
    if(!window || active()!=t) return;
    const GError *e=gtk_directory_list_get_error(t->dir);
    g_autoptr(GtkBitset) s=gtk_selection_model_get_selection(GTK_SELECTION_MODEL(t->selection));
    guint n=g_list_model_get_n_items(G_LIST_MODEL(t->selection)),k=gtk_bitset_get_size(s);
    gtk_widget_set_sensitive(empty_button,!jobs && g_list_model_get_n_items(G_LIST_MODEL(t->dir))>0);
    guint64 bytes=0;
    if(k && k<=1000) {
        g_autoptr(GPtrArray) a=selected(t);
        for(guint j=0;j<a->len;j++) if(!folder(a->pdata[j])) bytes+=g_file_info_get_size(a->pdata[j]);
    }
    g_autofree char *size=bytes?g_format_size(bytes):NULL;
    g_autofree char *str=g_strdup_printf("%u %s   ·   %u selected%s%s%s%s",n,n==1?"item":"items",k,
        bytes?"   ·   ":"",bytes?size:"",t->space?"   ·   ":"",t->space?t->space:"");
    gtk_label_set_text(GTK_LABEL(status),e?e->message:gtk_directory_list_is_loading(t->dir)?"Loading…":
        !n?(t->query && *t->query?"No matching files":"Folder is empty"):str);
}
static void go(GtkWidget *w,GFile *f);
static void crumb_clicked(GtkWidget *w,GFile *f) {
    g_autoptr(GFile) hold=g_object_ref(f);
    go(w,hold);
}
static void toggle_active(GtkWidget *w,gboolean on) {
    if(on) gtk_widget_add_css_class(w,"suggested-action");
    else gtk_widget_remove_css_class(w,"suggested-action");
}
static void highlight(Tab *t) {
    for(GtkWidget *row=gtk_widget_get_first_child(places);row;row=gtk_widget_get_next_sibling(row)) {
        GtkWidget *b=gtk_widget_get_first_child(row);
        if(!b)continue;
        GObject *target=g_object_get_data(G_OBJECT(b),"target");
        if(G_IS_FILE(target)) toggle_active(b,g_file_equal(current(t),G_FILE(target)));
    }
    toggle_active(list_btn,list);toggle_active(grid_btn,!list);
}
static void breadcrumb(Tab *t) {
    GtkWidget *w;
    while((w=gtk_widget_get_first_child(crumbs)))gtk_box_remove(GTK_BOX(crumbs),w);
    GFile *f=g_object_ref(current(t));
    for(int j=0;f && j<3;j++) {
        g_autofree char *base=g_file_get_basename(f);
        g_autofree char *label=g_filename_display_name(base?base:"/");
        GFile *parent=g_file_get_parent(f);
        GtkWidget *b=gtk_button_new_with_label(!parent&&g_file_has_uri_scheme(f,"trash")?"Trash":label);
        GtkLabel *l=GTK_LABEL(gtk_button_get_child(GTK_BUTTON(b)));
        gtk_label_set_max_width_chars(l,14);gtk_label_set_ellipsize(l,PANGO_ELLIPSIZE_MIDDLE);
        gtk_widget_add_css_class(b,"flat");
        g_object_set_data_full(G_OBJECT(b),"file",f,g_object_unref);
        g_signal_connect(b,"clicked",G_CALLBACK(crumb_clicked),f);
        if(j)gtk_box_prepend(GTK_BOX(crumbs),gtk_image_new_from_icon_name("go-next-symbolic"));
        gtk_box_prepend(GTK_BOX(crumbs),b);
        f=parent;
    }
    g_clear_object(&f);
    GtkWidget *spacer=box(FALSE,0);gtk_widget_set_hexpand(spacer,TRUE);add(crumbs,spacer);
    add(crumbs,button("document-edit-symbolic","Edit location (Ctrl+L)","location"));
    gtk_stack_set_visible_child(GTK_STACK(path_stack),crumbs);
    highlight(t);
}
static void space_ready(GObject *o,GAsyncResult *r,gpointer data) {
    g_autoptr(GFileInfo) i=g_file_query_filesystem_info_finish(G_FILE(o),r,NULL);
    if(!window || !i || !g_file_info_has_attribute(i,"filesystem::free")) return;
    for(int j=0;j<gtk_notebook_get_n_pages(tabs);j++) {
        Tab *t=g_object_get_data(G_OBJECT(gtk_notebook_get_nth_page(tabs,j)),"tab");
        if(t && current(t) && g_file_equal(current(t),G_FILE(o))) {
            g_autofree char *s=g_format_size(g_file_info_get_attribute_uint64(i,"filesystem::free"));
            g_free(t->space);t->space=g_strconcat(s," free",NULL);summary(t);
        }
    }
}
static void space(GFile *f) {
    if(g_file_is_native(f))g_file_query_filesystem_info_async(f,"filesystem::free",G_PRIORITY_LOW,NULL,space_ready,NULL);
}
static void remember_position(Tab *t) {
    if(!current(t))return;
    double *v=g_new(double,1);
    *v=gtk_adjustment_get_value(gtk_scrolled_window_get_vadjustment(GTK_SCROLLED_WINDOW(t->page)));
    g_hash_table_replace(t->positions,g_file_get_uri(current(t)),v);
}
static gboolean restore_position(gpointer page) {
    Tab *t=g_object_get_data(G_OBJECT(page),"tab");
    if(!window || !t || !gtk_widget_get_parent(t->page) || !current(t)) return G_SOURCE_REMOVE;
    g_autofree char *uri=g_file_get_uri(current(t));
    double *p=g_hash_table_lookup(t->positions,uri);
    if(p)gtk_adjustment_set_value(gtk_scrolled_window_get_vadjustment(GTK_SCROLLED_WINDOW(page)),*p);
    if(t->reselect) {
        guint n=g_list_model_get_n_items(G_LIST_MODEL(t->selection));
        for(guint j=0;j<n;j++) {
            g_autoptr(GFileInfo) i=g_list_model_get_item(G_LIST_MODEL(t->selection),j);
            if(g_ptr_array_find_with_equal_func(t->reselect,file_of(i),(GEqualFunc)g_file_equal,NULL))
                gtk_selection_model_select_item(GTK_SELECTION_MODEL(t->selection),j,FALSE);
        }
        g_clear_pointer(&t->reselect,g_ptr_array_unref);
    }
    return G_SOURCE_REMOVE;
}
static void loaded(Tab *t) {
    summary(t);
    if(!gtk_directory_list_is_loading(t->dir) && current(t))
        g_timeout_add_full(G_PRIORITY_DEFAULT,70,restore_position,g_object_ref(t->page),g_object_unref);
}
static void sync_bar(Tab *t) {
    syncing=TRUE;
    breadcrumb(t);
    g_autofree char *path=g_file_get_parse_name(current(t));
    gtk_editable_set_text(GTK_EDITABLE(location),path);
    gtk_editable_set_text(GTK_EDITABLE(search),t->raw_query?t->raw_query:"");
    gtk_widget_set_visible(search,t->query!=NULL);
    gtk_widget_set_visible(trash_bar,g_file_has_uri_scheme(current(t),"trash"));
    gtk_widget_set_sensitive(back,t->pos>0);
    gtk_widget_set_sensitive(forward,t->pos+1<t->history->len);
    syncing=FALSE;
    summary(t);
}
static void navigate(Tab *t,GFile *f,gboolean record) {
    remember_position(t);
    g_clear_pointer(&t->reselect,g_ptr_array_unref);
    g_clear_pointer(&t->space,g_free);space(f);
    if(record) {
        if(t->history->len) g_ptr_array_set_size(t->history,t->pos+1);
        g_ptr_array_add(t->history,g_object_ref(f));
        t->pos=t->history->len-1;
    }
    g_clear_pointer(&t->query,g_free);
    g_clear_pointer(&t->raw_query,g_free);
    gtk_filter_changed(GTK_FILTER(t->filter),GTK_FILTER_CHANGE_DIFFERENT);
    gtk_directory_list_set_file(t->dir,f);
    g_autofree char *base=g_file_get_basename(f);
    g_autofree char *title=g_filename_display_name(base?base:"/");
    g_autoptr(GFile) parent=g_file_get_parent(f);
    const char *label=g_file_has_uri_scheme(f,"trash") && !parent?"Trash":title;
    gtk_label_set_text(GTK_LABEL(t->title),label);
    gtk_widget_set_tooltip_text(t->title,label);
    if(t==active()) sync_bar(t);
}
static void refresh(void) {
    Tab *t=active();
    g_autoptr(GFile) f=g_object_ref(current(t));
    remember_position(t);
    if(!t->reselect) {
        g_autoptr(GPtrArray) a=selected(t);
        t->reselect=g_ptr_array_new_with_free_func(g_object_unref);
        for(guint j=0;j<a->len;j++)g_ptr_array_add(t->reselect,g_object_ref(file_of(a->pdata[j])));
    }
    space(f);
    gtk_directory_list_set_file(t->dir,NULL);
    gtk_directory_list_set_file(t->dir,f);
    summary(t);
}
static void open_file(GFile *f) {
    if(g_file_query_file_type(f,0,NULL)==G_FILE_TYPE_DIRECTORY) navigate(active(),f,TRUE);
    else {
        g_autofree char *uri=g_file_get_uri(f);
        GError *e=NULL;
        g_app_info_launch_default_for_uri(uri,NULL,&e);
        report(e);
    }
}
static void activate_item(GtkWidget *w,guint pos,Tab *t) {
    g_autoptr(GFileInfo) i=g_list_model_get_item(G_LIST_MODEL(t->selection),pos);
    if(i) open_file(file_of(i));
}

/* Recycled cells accept a thumbnail only while bound to the same file. */
static void thumbnail(GObject *source,GAsyncResult *res,gpointer data) {
    g_autoptr(GtkImage) image=data;
    g_autoptr(GdkPixbuf) pix=gdk_pixbuf_new_from_stream_finish(res,NULL);
    if(pix && g_object_get_data(G_OBJECT(image),"stream")==source) {
        g_autoptr(GdkTexture) tex=gdk_texture_new_for_pixbuf(pix);
        gtk_image_set_from_paintable(image,GDK_PAINTABLE(tex));
    }
}
static void stream_ready(GObject *source,GAsyncResult *res,gpointer data) {
    GtkImage *img=data;
    g_autoptr(GFileInputStream) s=g_file_read_finish(G_FILE(source),res,NULL);
    if(s && g_object_get_data(G_OBJECT(img),"source")==source) {
        g_object_set_data(G_OBJECT(img),"stream",s);
        int size=gtk_image_get_pixel_size(img);
        gdk_pixbuf_new_from_stream_at_scale_async(G_INPUT_STREAM(s),size,size,TRUE,g_object_get_data(G_OBJECT(img),"cancel"),thumbnail,img);
    } else g_object_unref(img);
}
static void popup(GtkGestureClick *g,int count,double x,double y,gpointer data) {
    GtkListItem *it=data;
    if(it) {
        GtkSelectionModel *m=GTK_SELECTION_MODEL(active()->selection);
        guint k=gtk_list_item_get_position(it);
        if(!gtk_selection_model_is_selected(m,k)) gtk_selection_model_select_item(m,k,TRUE);
    }
    GFileInfo *info=it?gtk_list_item_get_item(it):NULL;
    g_autoptr(GMenu) options=g_menu_new();
    gboolean trash=g_file_has_uri_scheme(current(active()),"trash");
    g_autoptr(GPtrArray) a=selected(active());
    if(!it) {
        gtk_selection_model_unselect_all(GTK_SELECTION_MODEL(active()->selection));
        if(!trash) {
            g_menu_append(options,"New Folder","win.folder");
            g_menu_append(options,"New File","win.file");
            g_menu_append(options,"Paste","win.paste");
            g_menu_append(options,"Open in Terminal","win.terminal");
            g_menu_append(options,"Properties","win.here");
        } else if(gtk_widget_is_sensitive(empty_button)) g_menu_append(options,"Empty Trash…","win.empty");
        g_menu_append(options,"Select All","win.all");
        g_menu_append(options,"Refresh","win.reload");
    } else if(trash) {
        g_menu_append(options,"Restore","win.restore");
        g_menu_append(options,"Delete Permanently…","win.delete");
        if(a->len==1)g_menu_append(options,"Properties","win.properties");
    } else {
        if(a->len==1) {
            g_menu_append(options,"Open","win.open");
            if(folder(info)) {
                g_menu_append(options,"Open in New Tab","win.opentab");
                g_menu_append(options,"Paste Into Folder","win.into");
                g_menu_append(options,"Open in Terminal","win.termhere");
            } else g_menu_append(options,"Open With…","win.with");
        }
        g_menu_append(options,"Cut","win.cut");g_menu_append(options,"Copy","win.copy");
        if(a->len==1)g_menu_append(options,"Rename…","win.rename");
        g_menu_append(options,"Move to Trash","win.trash");
        g_menu_append(options,"Compress to ZIP…","win.zip");
        if(a->len==1) {
            g_autofree char *s=g_ascii_strdown(g_file_info_get_name(info),-1);
            if(!folder(info) && (g_str_has_suffix(s,".zip")||g_str_has_suffix(s,".tar")||
                g_str_has_suffix(s,".tar.gz")||g_str_has_suffix(s,".tar.xz")||g_str_has_suffix(s,".7z")))
                g_menu_append(options,"Extract Here","win.extract");
            g_menu_append(options,"Properties","win.properties");
        }
    }
    gtk_popover_menu_set_menu_model(GTK_POPOVER_MENU(menu),G_MENU_MODEL(options));
    GtkWidget *w=gtk_event_controller_get_widget(GTK_EVENT_CONTROLLER(g));
    graphene_point_t pt;
    if(gtk_widget_compute_point(w,gtk_widget_get_parent(menu),&GRAPHENE_POINT_INIT(x,y),&pt)) {
        gtk_popover_set_pointing_to(GTK_POPOVER(menu),&(GdkRectangle){pt.x,pt.y,1,1});
        gtk_popover_popup(GTK_POPOVER(menu));
    }
    gtk_gesture_set_state(GTK_GESTURE(g),GTK_EVENT_SEQUENCE_CLAIMED);
}
static void context(GtkWidget *w,GtkListItem *it) {
    GtkGesture *g=gtk_gesture_click_new();
    gtk_gesture_single_set_button(GTK_GESTURE_SINGLE(g),3);
    g_signal_connect(g,"pressed",G_CALLBACK(popup),it);
    gtk_widget_add_controller(w,GTK_EVENT_CONTROLLER(g));
}
static GdkContentProvider *provider(GPtrArray *a) {
    if(!a->len) return NULL;
    g_autofree GFile **files=g_new(GFile*,a->len);
    for(guint j=0;j<a->len;j++) files[j]=file_of(a->pdata[j]);
    GdkFileList *fl=gdk_file_list_new_from_array(files,a->len);
    GdkContentProvider *result=gdk_content_provider_new_typed(GDK_TYPE_FILE_LIST,fl);
    g_boxed_free(GDK_TYPE_FILE_LIST,fl);
    return result;
}
static GdkContentProvider *clipboard_files(GPtrArray *files,gboolean cut) {
    g_autoptr(GString) uris=g_string_new(cut?"cut":"copy");
    g_autofree GFile **array=g_new(GFile*,files->len);
    for(guint j=0;j<files->len;j++) {
        array[j]=files->pdata[j];
        g_autofree char *uri=g_file_get_uri(array[j]);
        g_string_append_c(uris,'\n');g_string_append(uris,uri);
    }
    GdkFileList *fl=gdk_file_list_new_from_array(array,files->len);
    g_autoptr(GBytes) bytes=g_bytes_new(uris->str,uris->len);
    GdkContentProvider *providers[]={gdk_content_provider_new_typed(GDK_TYPE_FILE_LIST,fl),
        gdk_content_provider_new_for_bytes("x-special/gnome-copied-files",bytes)};
    g_boxed_free(GDK_TYPE_FILE_LIST,fl);
    return gdk_content_provider_new_union(providers,2);
}
static GdkContentProvider *drag(GtkDragSource *s,double x,double y,GtkListItem *it) {
    GtkSelectionModel *m=GTK_SELECTION_MODEL(active()->selection);
    guint k=gtk_list_item_get_position(it);
    if(!gtk_selection_model_is_selected(m,k)) gtk_selection_model_select_item(m,k,TRUE);
    g_autoptr(GPtrArray) a=selected(active());
    return provider(a);
}
static gboolean drop(GtkDropTarget *target,const GValue *value,double x,double y,gpointer data);
static void destination(GtkWidget *w,GtkListItem *it) {
    GtkDropTarget *d=gtk_drop_target_new(GDK_TYPE_FILE_LIST,GDK_ACTION_COPY);
    g_signal_connect(d,"drop",G_CALLBACK(drop),it);
    gtk_widget_add_controller(w,GTK_EVENT_CONTROLLER(d));
}
static void mark_drag(GtkDragSource *s,GdkDrag *d,gpointer data) {
    g_object_set_data(G_OBJECT(d),"local",GINT_TO_POINTER(1));
}
static void middle(GtkGestureClick *g,int n,double x,double y,GtkListItem *it) {
    GFileInfo *i=gtk_list_item_get_item(it);
    if(i && folder(i)) new_tab(file_of(i));
}
static void setup(GtkSignalListItemFactory *factory,GtkListItem *it,gpointer mode) {
    gboolean row=GPOINTER_TO_INT(mode);
    GtkWidget *b=box(!row,8),*img=gtk_image_new(),*label=gtk_label_new(NULL);
    margin(b,row?6:12);
    gtk_image_set_pixel_size(GTK_IMAGE(img),row?32:72);
    gtk_label_set_ellipsize(GTK_LABEL(label),PANGO_ELLIPSIZE_MIDDLE);
    gtk_label_set_max_width_chars(GTK_LABEL(label),row?40:14);
    add(b,img); add(b,label);
    if(row) {
        gtk_label_set_xalign(GTK_LABEL(label),0);
        gtk_widget_set_hexpand(label,TRUE);
        GtkWidget *meta=gtk_label_new(NULL);
        gtk_widget_add_css_class(meta,"dim-label");
        add(b,meta);
    } else {
        gtk_widget_set_size_request(b,100,-1);
        gtk_label_set_wrap(GTK_LABEL(label),TRUE);
        gtk_label_set_wrap_mode(GTK_LABEL(label),PANGO_WRAP_WORD_CHAR);
        gtk_label_set_justify(GTK_LABEL(label),GTK_JUSTIFY_CENTER);
        gtk_label_set_lines(GTK_LABEL(label),2);
    }
    gtk_list_item_set_child(it,b);
    GtkGesture *middle_click=gtk_gesture_click_new();
    gtk_gesture_single_set_button(GTK_GESTURE_SINGLE(middle_click),2);
    g_signal_connect(middle_click,"pressed",G_CALLBACK(middle),it);
    gtk_widget_add_controller(b,GTK_EVENT_CONTROLLER(middle_click));
    context(b,it);
    destination(b,it);
    GtkDragSource *s=gtk_drag_source_new();
    g_signal_connect(s,"drag-begin",G_CALLBACK(mark_drag),NULL);
    gtk_drag_source_set_actions(s,GDK_ACTION_COPY);
    g_signal_connect(s,"prepare",G_CALLBACK(drag),it);
    gtk_widget_add_controller(b,GTK_EVENT_CONTROLLER(s));
}
static void unbind_cell(GtkSignalListItemFactory *factory,GtkListItem *it,gpointer mode) {
    GtkWidget *b=gtk_list_item_get_child(it),*img=gtk_widget_get_first_child(b);
    GCancellable *cancel=g_object_get_data(G_OBJECT(img),"cancel");
    if(cancel)g_cancellable_cancel(cancel);
    g_object_set_data(G_OBJECT(img),"source",NULL);
    g_object_set_data(G_OBJECT(img),"stream",NULL);
    g_object_set_data(G_OBJECT(img),"cancel",NULL);
    g_object_set_data(G_OBJECT(b),"cell-file",NULL);
}
static void bind_cell(GtkSignalListItemFactory *factory,GtkListItem *it,gpointer mode) {
    GFileInfo *i=gtk_list_item_get_item(it);
    GtkWidget *b=gtk_list_item_get_child(it),*img=gtk_widget_get_first_child(b);
    GtkWidget *label=gtk_widget_get_next_sibling(img);
    gtk_label_set_text(GTK_LABEL(label),g_file_info_get_display_name(i));
    gtk_widget_set_tooltip_text(b,g_file_info_get_display_name(i));
    gtk_image_set_from_gicon(GTK_IMAGE(img),g_file_info_get_icon(i));
    g_object_set_data(G_OBJECT(img),"stream",NULL);
    GFile *f=file_of(i);
    g_object_set_data_full(G_OBJECT(b),"cell-file",g_object_ref(f),g_object_unref);
    dim_one(b);
    g_object_set_data(G_OBJECT(img),"source",f);
    const char *type=g_file_info_get_content_type(i);
    if(type && g_str_has_prefix(type,"image/") && g_file_is_native(f) &&
       g_file_info_get_file_type(i)==G_FILE_TYPE_REGULAR && g_file_info_get_size(i)<32*1024*1024)
    {
        GCancellable *cancel=g_cancellable_new();
        g_object_set_data_full(G_OBJECT(img),"cancel",cancel,g_object_unref);
        const char *path=g_file_info_get_attribute_byte_string(i,"thumbnail::path");
        g_autoptr(GFile) source=path && g_file_info_get_attribute_boolean(i,"thumbnail::is-valid")?
            g_file_new_for_path(path):g_object_ref(f);
        g_object_set_data_full(G_OBJECT(img),"source",g_object_ref(source),g_object_unref);
        g_file_read_async(source,G_PRIORITY_LOW,cancel,stream_ready,g_object_ref(img));
    }
    if(mode) {
        g_autofree char *size=folder(i)?g_strdup(""):g_format_size(g_file_info_get_size(i));
        g_autoptr(GDateTime) dt=g_file_info_get_modification_date_time(i);
        g_autofree char *date=dt?g_date_time_format(dt,"%d %b %Y  %H:%M"):g_strdup("");
        g_autofree char *s=g_strdup_printf("%s      %s",size,date);
        gtk_label_set_text(GTK_LABEL(gtk_widget_get_next_sibling(label)),s);
    }
}

static void update(Tab *t) {
    GtkListItemFactory *factory=gtk_signal_list_item_factory_new();
    g_signal_connect(factory,"setup",G_CALLBACK(setup),GINT_TO_POINTER(list));
    g_signal_connect(factory,"unbind",G_CALLBACK(unbind_cell),NULL);
    g_signal_connect(factory,"bind",G_CALLBACK(bind_cell),GINT_TO_POINTER(list));
    GtkSelectionModel *m=GTK_SELECTION_MODEL(g_object_ref(t->selection));
    t->view=list?gtk_list_view_new(m,factory):gtk_grid_view_new(m,factory);
    if(!list) gtk_grid_view_set_min_columns(GTK_GRID_VIEW(t->view),1);
    g_signal_connect(t->view,"activate",G_CALLBACK(activate_item),t);
    context(t->view,NULL);
    destination(t->view,NULL);
    gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(t->page),t->view);
}
static void free_tab(gpointer p) {
    Tab *t=p;
    g_signal_handlers_disconnect_by_data(t->selection,t);
    g_signal_handlers_disconnect_by_data(t->dir,t);
    g_object_unref(t->selection);
    g_ptr_array_unref(t->history);
    g_free(t->query);
    g_free(t->raw_query);g_free(t->space);
    g_hash_table_unref(t->positions);
    g_clear_pointer(&t->reselect,g_ptr_array_unref);
    g_free(t);
}
static void close_tab(GtkWidget *w,Tab *t) {
    if(gtk_notebook_get_n_pages(tabs)==1) gtk_window_close(window);
    else {
        gtk_notebook_remove_page(tabs,gtk_notebook_page_num(tabs,t->page));
        gtk_notebook_set_show_tabs(tabs,gtk_notebook_get_n_pages(tabs)>1);
    }
}
static void new_tab(GFile *f) {
    Tab *t=g_new0(Tab,1);
    t->positions=g_hash_table_new_full(g_str_hash,g_str_equal,g_free,g_free);
    t->history=g_ptr_array_new_with_free_func(g_object_unref);
    t->dir=gtk_directory_list_new("standard::name,standard::display-name,standard::type,standard::is-hidden,standard::is-symlink,standard::icon,standard::content-type,standard::size,time::modified,trash::orig-path,trash::deletion-date,unix::mode,owner::user,thumbnail::path,thumbnail::is-valid",NULL);
    t->filter=gtk_custom_filter_new(matches,t,NULL);
    t->sort=gtk_custom_sorter_new(compare,NULL,NULL);
    GtkFilterListModel *filtered=gtk_filter_list_model_new(G_LIST_MODEL(t->dir),GTK_FILTER(t->filter));
    GtkSortListModel *sorted=gtk_sort_list_model_new(G_LIST_MODEL(filtered),GTK_SORTER(t->sort));
    t->selection=gtk_multi_selection_new(G_LIST_MODEL(sorted));
    t->page=gtk_scrolled_window_new();
    g_object_set_data_full(G_OBJECT(t->page),"tab",t,free_tab);
    GtkWidget *label=box(FALSE,4),*close=button("window-close-symbolic","Close tab",NULL);
    t->title=gtk_label_new(NULL);
    gtk_widget_set_size_request(t->title,96,-1);
    gtk_label_set_max_width_chars(GTK_LABEL(t->title),18);
    gtk_label_set_ellipsize(GTK_LABEL(t->title),PANGO_ELLIPSIZE_END);
    add(label,t->title); add(label,close);
    g_signal_connect(close,"clicked",G_CALLBACK(close_tab),t);
    update(t);
    navigate(t,f,TRUE);
    g_signal_connect_swapped(t->selection,"items-changed",G_CALLBACK(summary),t);
    g_signal_connect_swapped(t->selection,"selection-changed",G_CALLBACK(summary),t);
    g_signal_connect_swapped(t->dir,"notify::loading",G_CALLBACK(loaded),t);
    int page=gtk_notebook_append_page(tabs,t->page,label);
    gtk_notebook_set_show_tabs(tabs,gtk_notebook_get_n_pages(tabs)>1);
    gtk_notebook_set_current_page(tabs,page);
    gtk_notebook_set_tab_reorderable(tabs,t->page,TRUE);
    sync_bar(t);
}
static void switched(GtkNotebook *book,GtkWidget *page,guint pos,gpointer data) {
    sync_bar(g_object_get_data(G_OBJECT(page),"tab"));
}
static void entered(GtkEntry *entry,gpointer data) {
    const char *s=gtk_editable_get_text(GTK_EDITABLE(entry));
    g_autoptr(GFile) f=g_file_parse_name(s);
    if(!g_file_query_exists(f,NULL)) {error_msg("Location does not exist or is unavailable.");return;}
    open_file(f);
    gtk_widget_grab_focus(active()->view);
}
static void changed(GtkEditable *entry,gpointer data) {
    if(syncing || !active()) return;
    Tab *t=active();
    g_free(t->query);
    g_free(t->raw_query);
    t->raw_query=g_strdup(gtk_editable_get_text(entry));
    t->query=g_utf8_casefold(t->raw_query,-1);
    gtk_filter_changed(GTK_FILTER(t->filter),GTK_FILTER_CHANGE_DIFFERENT);
}

#include "operations.inc"
static void confirm_empty(AdwAlertDialog *dialog,const char *response,gpointer data) {
    if(strcmp(response,"empty") || jobs) return;
    g_autoptr(GPtrArray) entries=g_ptr_array_new_with_free_func(g_object_unref);
    g_autoptr(GFile) root=g_file_new_for_uri("trash:///");
    run_batch("empty",entries,root);
}
static void ask_empty(void) {
    if(jobs) return;
    AdwAlertDialog *d=ADW_ALERT_DIALOG(adw_alert_dialog_new("Empty Trash?",
        "All items in Trash will be permanently deleted, including hidden items and those outside your search. This cannot be undone."));
    adw_alert_dialog_add_responses(d,"cancel","Cancel","empty","Empty Trash",NULL);
    adw_alert_dialog_set_default_response(d,"cancel");
    adw_alert_dialog_set_close_response(d,"cancel");
    adw_alert_dialog_set_response_appearance(d,"empty",ADW_RESPONSE_DESTRUCTIVE);
    g_signal_connect(d,"response",G_CALLBACK(confirm_empty),NULL);
    adw_dialog_present(ADW_DIALOG(d),GTK_WIDGET(window));
}
static void receive(const GValue *v,GFile *dest,gboolean cut) {
    g_autoptr(GPtrArray) a=g_ptr_array_new_with_free_func(g_object_unref);
    for(GSList *l=gdk_file_list_get_files(g_value_get_boxed(v));l;l=l->next)
        g_ptr_array_add(a,g_object_ref(l->data));
    run_batch(cut?"move":"copy",a,dest);
}
static gboolean drop(GtkDropTarget *target,const GValue *value,double x,double y,gpointer data) {
    GFileInfo *i=data?gtk_list_item_get_item(data):NULL;
    GtkWidget *w=gtk_event_controller_get_widget(GTK_EVENT_CONTROLLER(target));
    GFile *dest=g_object_get_data(G_OBJECT(w),"drop-to");
    if(!dest) dest=i&&folder(i)?file_of(i):current(active());
    GdkModifierType mods=gtk_event_controller_get_current_event_state(GTK_EVENT_CONTROLLER(target));
    GdkDrop *d=gtk_drop_target_get_current_drop(target);
    gboolean internal=d && gdk_drop_get_drag(d) && g_object_get_data(G_OBJECT(gdk_drop_get_drag(d)),"local");
    gboolean move=internal && (mods&GDK_SHIFT_MASK);
    if(internal && !(mods&GDK_CONTROL_MASK) && g_file_is_native(dest)) {
        GSList *l=gdk_file_list_get_files(g_value_get_boxed(value));
        struct stat a,b;
        if(l && g_file_is_native(l->data) && !lstat(g_file_peek_path(l->data),&a) &&
           !stat(g_file_peek_path(dest),&b) && a.st_dev==b.st_dev) move=TRUE;
    }
    receive(value,dest,move);
    return TRUE;
}
static void paste(GObject *o,GAsyncResult *res,gpointer data) {
    g_autoptr(GFile) dest=data;
    GError *e=NULL;
    const GValue *v=gdk_clipboard_read_value_finish(GDK_CLIPBOARD(o),res,&e);
    busy(-1);
    if(v) receive(v,dest,FALSE);
    if(!g_error_matches(e,G_IO_ERROR,G_IO_ERROR_CANCELLED)) report(e);
    else g_clear_error(&e);
}
static void paste_to(GFile *dir) {
    if(jobs) {notice("An operation is in progress.");return;}
    GdkClipboard *cb=gtk_widget_get_clipboard(GTK_WIDGET(window));
    if(cut_provider && cut_provider==gdk_clipboard_get_content(cb)) run_batch("move",cut_files,dir);
    else {
        busy(1);
        gdk_clipboard_read_value_async(cb,GDK_TYPE_FILE_LIST,0,cancel_job,paste,g_object_ref(dir));
    }
}
#include "archives.inc"
static void apply_name(AdwAlertDialog *d,const char *response,gpointer data) {
    if(strcmp(response,"ok")) return;
    GFile *f=g_object_get_data(G_OBJECT(d),"file");
    const char *s=gtk_editable_get_text(GTK_EDITABLE(adw_alert_dialog_get_extra_child(d)));
    if(!*s || strchr(s,'/') || !strcmp(s,".") || !strcmp(s,"..")) {
        error_msg("Enter a valid name without slashes."); return;
    }
    GError *e=NULL;
    if(!strcmp(data,"rename")) {
        g_autoptr(GFile) renamed=g_file_set_display_name(f,s,NULL,&e);
    } else {
        g_autoptr(GFile) out=g_file_get_child(f,s);
        if(!strcmp(data,"folder")) g_file_make_directory(out,NULL,&e);
        else { g_autoptr(GFileOutputStream) stream=g_file_create(out,0,NULL,&e); }
    }
    if(!e) {
        Tab *t=active();
        g_clear_pointer(&t->reselect,g_ptr_array_unref);
        t->reselect=file_array();
        g_ptr_array_add(t->reselect,g_file_get_child(current(t),s));
        refresh();
    }
    report(e);
}
static void prompt(const char *op,GFile *f) {
    gboolean rename=!strcmp(op,"rename");
    AdwAlertDialog *d=ADW_ALERT_DIALOG(adw_alert_dialog_new(rename?"Rename":!strcmp(op,"folder")?"New Folder":"New File",NULL));
    GtkWidget *w=gtk_entry_new();
    if(rename) {
        g_autofree char *name=g_file_get_basename(f);
        gtk_editable_set_text(GTK_EDITABLE(w),name);
    }
    adw_alert_dialog_set_extra_child(d,w);
    adw_alert_dialog_add_responses(d,"cancel","Cancel","ok",rename?"Rename":"Create",NULL);
    adw_alert_dialog_set_default_response(d,"ok");
    adw_alert_dialog_set_response_appearance(d,"ok",ADW_RESPONSE_SUGGESTED);
    gtk_entry_set_activates_default(GTK_ENTRY(w),TRUE);
    g_object_set_data_full(G_OBJECT(d),"file",g_object_ref(f),g_object_unref);
    g_signal_connect(d,"response",G_CALLBACK(apply_name),(gpointer)g_intern_string(op));
    adw_dialog_present(ADW_DIALOG(d),GTK_WIDGET(window));
    gtk_widget_grab_focus(w);
}
static void permissions(AdwAlertDialog *d,const char *response,gpointer data) {
    if(strcmp(response,"ok")) return;
    GtkGrid *grid=GTK_GRID(adw_alert_dialog_get_extra_child(d));
    guint mode=0;
    for(int j=0;j<9;j++) {
        GtkWidget *w=gtk_grid_get_child_at(grid,j%3+1,j/3+1);
        if(gtk_check_button_get_active(GTK_CHECK_BUTTON(w)))mode|=0400>>j;
    }
    GError *e=NULL;
    g_file_set_attribute_uint32(data,"unix::mode",mode,G_FILE_QUERY_INFO_NOFOLLOW_SYMLINKS,NULL,&e);
    report(e);
}
static void measured(GObject *obj,GAsyncResult *res,gpointer data) {
    g_autoptr(AdwAlertDialog) d=data;
    guint64 size=0;
    const char *body=g_object_get_data(G_OBJECT(d),"body");
    if(g_file_measure_disk_usage_finish(G_FILE(obj),res,&size,NULL,NULL,NULL)) {
        g_autofree char *s=g_format_size(size);
        g_autofree char *desc=g_strdup_printf("%s\nFolder contents · %s",body,s);
        adw_alert_dialog_set_body(d,desc);
    }
}
static void stop_measure(AdwDialog *d,GCancellable *c) {g_cancellable_cancel(c);}
static void properties(GFileInfo *i) {
    GFile *f=file_of(i);
    g_autofree char *path=g_file_get_parse_name(f),*size=g_format_size(g_file_info_get_size(i));
    const char *owner=g_file_info_get_attribute_string(i,"owner::user");
    const char *orig=g_file_info_get_attribute_byte_string(i,"trash::orig-path");
    const char *deleted=g_file_info_get_attribute_string(i,"trash::deletion-date");
    g_autoptr(GDateTime) dt=g_file_info_get_modification_date_time(i);
    g_autofree char *date=dt?g_date_time_format(dt,"%d %b %Y, %H:%M"):g_strdup("Unknown");
    g_autofree char *original=orig?g_filename_display_name(orig):NULL;
    g_autofree char *desc=g_strdup_printf("%s\n%s · %s\nOwner: %s\nModified: %s%s%s%s%s",path,
        g_file_info_get_content_type(i)?:"Item",folder(i)?"Folder":size,owner?:"Unknown",date,
        orig?"\nOriginal location: ":"",original?:"",deleted?"\nDeleted: ":"",deleted?:"");
    AdwAlertDialog *d=ADW_ALERT_DIALOG(adw_alert_dialog_new("Properties",desc));
    if(folder(i) && g_file_is_native(f) && !g_file_info_get_is_symlink(i)) {
        GCancellable *c=g_cancellable_new();
        g_object_set_data_full(G_OBJECT(d),"cancel",c,g_object_unref);
        g_signal_connect(d,"closed",G_CALLBACK(stop_measure),c);
        g_object_set_data_full(G_OBJECT(d),"body",g_strdup(desc),g_free);
        g_file_measure_disk_usage_async(f,G_FILE_MEASURE_APPARENT_SIZE|G_FILE_MEASURE_NO_XDEV|G_FILE_MEASURE_REPORT_ANY_ERROR,
            G_PRIORITY_LOW,c,NULL,NULL,measured,g_object_ref(d));
    }
    adw_alert_dialog_add_response(d,"close","Close");
    guint mode=g_file_info_get_attribute_uint32(i,"unix::mode");
    if(g_file_is_native(f) && !g_file_info_get_is_symlink(i) && mode && !(mode&07000)) {
        GtkWidget *grid=gtk_grid_new();
        gtk_widget_set_halign(grid,GTK_ALIGN_CENTER);
        gtk_grid_set_row_spacing(GTK_GRID(grid),6);gtk_grid_set_column_spacing(GTK_GRID(grid),12);
        const char *groups[]={"Owner","Group","Others"},*bits[]={"Read","Write","Execute"};
        for(int j=0;j<3;j++) {
            gtk_grid_attach(GTK_GRID(grid),gtk_label_new(groups[j]),0,j+1,1,1);
            gtk_grid_attach(GTK_GRID(grid),gtk_label_new(bits[j]),j+1,0,1,1);
        }
        for(int j=0;j<9;j++) {
            GtkWidget *w=gtk_check_button_new();
            gtk_widget_set_halign(w,GTK_ALIGN_CENTER);
            gtk_check_button_set_active(GTK_CHECK_BUTTON(w),(mode&(0400>>j))!=0);
            gtk_grid_attach(GTK_GRID(grid),w,j%3+1,j/3+1,1,1);
        }
        adw_alert_dialog_set_extra_child(d,grid);
        adw_alert_dialog_add_response(d,"ok","Apply");
        g_signal_connect(d,"response",G_CALLBACK(permissions),f);
        g_object_set_data_full(G_OBJECT(d),"file",g_object_ref(f),g_object_unref);
    }
    adw_dialog_present(ADW_DIALOG(d),GTK_WIDGET(window));
}
static void chosen(GtkDialog *d,int result,GFile *f) {
    if(result==GTK_RESPONSE_OK) {
        g_autoptr(GAppInfo) app=gtk_app_chooser_get_app_info(GTK_APP_CHOOSER(d));
        GList files={.data=f};
        GError *e=NULL;
        if(app) g_app_info_launch(app,&files,NULL,&e);
        report(e);
    }
    gtk_window_destroy(GTK_WINDOW(d));
}
static void go(GtkWidget *w,GFile *f) { navigate(active(),f,TRUE); }
static void unmounted(GObject *obj,GAsyncResult *res,gpointer data) {
    GError *e=NULL;
    if(data) g_mount_eject_with_operation_finish(G_MOUNT(obj),res,&e);
    else g_mount_unmount_with_operation_finish(G_MOUNT(obj),res,&e);
    if(!e && window) notice("Drive safely removed");
    busy(-1);
    report(e);
}
static void eject(GtkWidget *w,GMount *mount) {
    g_autoptr(GMountOperation) op=gtk_mount_operation_new(window);
    if(jobs){notice("Wait for file operations to finish before ejecting.");return;}
    busy(1);
    if(g_mount_can_eject(mount))
        g_mount_eject_with_operation(mount,0,op,cancel_job,unmounted,GINT_TO_POINTER(1));
    else g_mount_unmount_with_operation(mount,0,op,cancel_job,unmounted,NULL);
}
static void mounted(GObject *obj,GAsyncResult *res,gpointer data) {
    GError *e=NULL;
    busy(-1);
    if(g_volume_mount_finish(G_VOLUME(obj),res,&e)) {
        g_autoptr(GMount) m=g_volume_get_mount(G_VOLUME(obj));
        if(m) {g_autoptr(GFile) root=g_mount_get_root(m); go(NULL,root);}
    }
    report(e);
}
static void drive_gone(GVolumeMonitor *m,GMount *mount,gpointer unused) {
    g_autoptr(GFile) root=g_mount_get_root(mount),home=g_file_new_for_path(g_get_home_dir());
    for(int j=0;j<gtk_notebook_get_n_pages(tabs);j++) {
        Tab *t=g_object_get_data(G_OBJECT(gtk_notebook_get_nth_page(tabs,j)),"tab");
        if(g_file_equal(current(t),root)||g_file_has_prefix(current(t),root))navigate(t,home,TRUE);
    }
}
static void mount_drive(GtkWidget *w,GVolume *v) {
    g_autoptr(GMountOperation) op=gtk_mount_operation_new(window);
    if(jobs)return;
    busy(1);g_volume_mount(v,0,op,cancel_job,mounted,NULL);
}
static void place(const char *icon,const char *label,GFile *f,GMount *mount,GVolume *volume) {
    GtkWidget *row=box(FALSE,0),*b=gtk_button_new(),*content=box(FALSE,10),*text=gtk_label_new(label);
    gtk_label_set_ellipsize(GTK_LABEL(text),PANGO_ELLIPSIZE_END);
    gtk_label_set_xalign(GTK_LABEL(text),0);
    gtk_widget_set_hexpand(text,TRUE);
    gtk_widget_set_hexpand(b,TRUE);
    gtk_widget_add_css_class(b,"flat");
    add(content,gtk_image_new_from_icon_name(icon)); add(content,text);
    gtk_button_set_child(GTK_BUTTON(b),content);
    gtk_widget_set_tooltip_text(b,label);
    if(f && !g_file_has_uri_scheme(f,"trash")) {
        g_object_set_data(G_OBJECT(b),"drop-to",f);
        destination(b,NULL);
    }
    GObject *target=volume?G_OBJECT(volume):G_OBJECT(f);
    g_object_set_data_full(G_OBJECT(b),"target",g_object_ref(target),g_object_unref);
    g_signal_connect(b,"clicked",volume?G_CALLBACK(mount_drive):G_CALLBACK(go),target);
    add(row,b);
    if(mount && (g_mount_can_eject(mount)||g_mount_can_unmount(mount))) {
        GtkWidget *e=button("media-eject-symbolic","Eject or unmount",NULL);
        g_object_set_data_full(G_OBJECT(e),"mount",g_object_ref(mount),g_object_unref);
        g_signal_connect(e,"clicked",G_CALLBACK(eject),mount);
        add(row,e);
    }
    add(places,row);
}
static void sidebar(void) {
    GtkWidget *w;
    while((w=gtk_widget_get_first_child(places))) gtk_box_remove(GTK_BOX(places),w);
    g_autoptr(GFile) home=g_file_new_for_path(g_get_home_dir()),trash=g_file_new_for_uri("trash:///"),root=g_file_new_for_path("/");
    place("user-home-symbolic","Home",home,NULL,NULL);
    const int dirs[]={G_USER_DIRECTORY_DOCUMENTS,G_USER_DIRECTORY_DOWNLOAD,G_USER_DIRECTORY_PICTURES,G_USER_DIRECTORY_MUSIC,G_USER_DIRECTORY_VIDEOS};
    const char *names[]={"Documents","Downloads","Pictures","Music","Videos"};
    const char *icons[]={"folder-documents-symbolic","folder-download-symbolic","folder-pictures-symbolic","folder-music-symbolic","folder-videos-symbolic"};
    for(int j=0;j<5;j++) {
        const char *s=g_get_user_special_dir(dirs[j]);
        g_autoptr(GFile) f=s?g_file_new_for_path(s):g_file_get_child(home,names[j]);
        if(!g_file_equal(f,home)) place(icons[j],names[j],f,NULL,NULL);
    }
    place("user-trash-symbolic","Trash",trash,NULL,NULL);
    add(places,gtk_separator_new(GTK_ORIENTATION_HORIZONTAL));
    g_auto(GStrv) uris=g_key_file_get_string_list(prefs,"View","bookmarks",NULL,NULL);
    for(int j=0;uris && uris[j];j++) {
        g_autoptr(GFile) f=g_file_new_for_uri(uris[j]);
        g_autofree char *s=g_file_get_basename(f);
        place("bookmark-new-symbolic",s,f,NULL,NULL);
    }
    place("drive-harddisk-symbolic","File System",root,NULL,NULL);
    GList *mounts=g_volume_monitor_get_mounts(monitor);
    for(GList *l=mounts;l;l=l->next) {
        g_autoptr(GFile) f=g_mount_get_root(l->data);
        g_autofree char *s=g_mount_get_name(l->data);
        if(!g_mount_is_shadowed(l->data)) place("drive-removable-media-symbolic",s,f,l->data,NULL);
    }
    g_list_free_full(mounts,g_object_unref);
    GList *volumes=g_volume_monitor_get_volumes(monitor);
    for(GList *l=volumes;l;l=l->next) {
        g_autoptr(GMount) m=g_volume_get_mount(l->data);
        g_autofree char *s=g_volume_get_name(l->data);
        if(!m && g_volume_can_mount(l->data)) place("drive-removable-media-symbolic",s,NULL,NULL,l->data);
    }
    g_list_free_full(volumes,g_object_unref);
    if(active()) highlight(active());
}
static void bookmark(GFile *dir) {
    g_autofree char *uri=g_file_get_uri(dir);
    g_auto(GStrv) old=g_key_file_get_string_list(prefs,"View","bookmarks",NULL,NULL);
    g_autoptr(GPtrArray) updated=g_ptr_array_new();
    gboolean found=FALSE;
    for(int j=0;old && old[j];j++)
        if(!strcmp(old[j],uri)) found=TRUE;
        else g_ptr_array_add(updated,old[j]);
    if(!found) g_ptr_array_add(updated,uri);
    g_ptr_array_add(updated,NULL);
    g_key_file_set_string_list(prefs,"View","bookmarks",(const char*const*)updated->pdata,updated->len-1);
    save(); sidebar();
}

#define IS(x) (strcmp(name,x)==0)
static void command(const char *name) {
    Tab *t=active();
    GFile *dir=current(t);
    GdkClipboard *cb=gtk_widget_get_clipboard(t->view);
    if(jobs && (IS("zip")||IS("extract")||IS("file")||IS("folder")||IS("rename")||IS("delete")||IS("trash")||IS("restore"))) {
        notice("Finish or cancel the current operation first.");return;
    }
    if(IS("cancel")) {if(cancel_job)g_cancellable_cancel(cancel_job);}
    else if(IS("undo")) {
        if(undo_files) run_batch("undo",undo_files,dir);
        else notice("No recent Trash operation to undo.");
    }
    else if(IS("empty")) ask_empty();
    else if(IS("back")) { if(t->pos) navigate(t,t->history->pdata[--t->pos],FALSE); }
    else if(IS("forward")) { if(t->pos+1<t->history->len) navigate(t,t->history->pdata[++t->pos],FALSE); }
    else if(IS("up")) {
        g_autoptr(GFile) parent=g_file_get_parent(dir);
        if(parent) navigate(t,parent,TRUE);
    } else if(IS("newtab")) new_tab(dir);
    else if(IS("close")) close_tab(NULL,t);
    else if(IS("reload")) refresh();
    else if(IS("bookmark")) bookmark(dir);
    else if(IS("location")) {
        gtk_stack_set_visible_child(GTK_STACK(path_stack),location);
        gtk_widget_grab_focus(location);
        gtk_editable_select_region(GTK_EDITABLE(location),0,-1);
    } else if(IS("search")) {
        if(!t->query) t->query=g_strdup("");
        gtk_widget_set_visible(search,TRUE);
        gtk_widget_grab_focus(search);
    } else if(IS("escape")) {
        if(cut_provider) clear_cut();
        gtk_editable_set_text(GTK_EDITABLE(search),"");
        g_clear_pointer(&t->query,g_free);
        sync_bar(t); gtk_widget_grab_focus(t->view);
    } else if(IS("list")||IS("grid")||IS("hidden")||IS("name")||IS("size")||IS("date")) {
        gboolean old=list;
        if(IS("hidden")) hidden=!hidden;
        else if(IS("list")||IS("grid")) list=IS("list");
        else order=IS("size")?1:IS("date")?2:0;
        for(int j=0;j<gtk_notebook_get_n_pages(tabs);j++) {
            Tab *p=g_object_get_data(G_OBJECT(gtk_notebook_get_nth_page(tabs,j)),"tab");
            if(old!=list) update(p);
            else if(IS("hidden")) gtk_filter_changed(GTK_FILTER(p->filter),GTK_FILTER_CHANGE_DIFFERENT);
            else gtk_sorter_changed(GTK_SORTER(p->sort),GTK_SORTER_CHANGE_DIFFERENT);
        }
        sync_bar(t);
        save();
    } else if(IS("system")||IS("light")||IS("dark")) {
        int scheme=IS("system")?ADW_COLOR_SCHEME_DEFAULT:IS("dark")?ADW_COLOR_SCHEME_FORCE_DARK:ADW_COLOR_SCHEME_FORCE_LIGHT;
        adw_style_manager_set_color_scheme(adw_style_manager_get_default(),scheme);
        g_key_file_set_integer(prefs,"View","scheme",scheme); save();
    } else if(IS("folder")||IS("file")) prompt(name,dir);
    else if(IS("paste")) paste_to(dir);
    else if(IS("here")) {
        GError *e=NULL;
        g_autoptr(GFileInfo) i=g_file_query_info(dir,"standard::*,unix::mode,owner::user",0,NULL,&e);
        if(i){g_file_info_set_attribute_object(i,"standard::file",G_OBJECT(dir));properties(i);}
        report(e);
    }
    else if(IS("terminal") || IS("termhere")) {
        g_autoptr(GPtrArray) choices=selected(t);
        if(IS("termhere") && choices->len==1)dir=file_of(choices->pdata[0]);
        GError *e=NULL;
        char *argv[]={"x-terminal-emulator",NULL};
        if(!g_file_is_native(dir)) {error_msg("Choose a local folder.");return;}
        g_spawn_async(g_file_peek_path(dir),argv,NULL,G_SPAWN_SEARCH_PATH,NULL,NULL,NULL,&e);
        report(e);
    } else if(IS("all")) gtk_selection_model_select_all(GTK_SELECTION_MODEL(t->selection));
    else {
        g_autoptr(GPtrArray) a=selected(t);
        if(!a->len) {error_msg("Select a file or folder first.");return;}
        GFileInfo *i=a->pdata[0];
        GFile *f=file_of(i);
        if(IS("copy")||IS("cut")) {
            g_autoptr(GPtrArray) files=file_array();
            for(guint j=0;j<a->len;j++)g_ptr_array_add(files,g_object_ref(file_of(a->pdata[j])));
            g_autoptr(GdkContentProvider) p=clipboard_files(files,IS("cut"));
            clear_cut();
            if(gdk_clipboard_set_content(cb,p)) {
                if(IS("cut")) {
                    remember_cut(p,files);
                }
                g_autofree char *s=g_strdup_printf("%u selected for %s",a->len,IS("cut")?"moving":"copying");
                notice(s);
            }
        } else if(IS("trash")||IS("restore")||IS("delete")) {
            g_autoptr(GPtrArray) files=g_ptr_array_new_with_free_func(g_object_unref);
            for(guint j=0;j<a->len;j++) g_ptr_array_add(files,g_object_ref(file_of(a->pdata[j])));
            if(IS("delete") || (IS("trash") && g_file_has_uri_scheme(dir,"trash"))) ask_delete(files);
            else run_batch(IS("trash")?"trash":"restore",files,dir);
        } else if(IS("zip")) archive_files(a,dir,FALSE);
        else if(a->len!=1) error_msg("Select just one item.");
        else if(IS("extract")) archive_files(a,dir,TRUE);
        else if(IS("open")) open_file(f);
        else if(IS("opentab")) new_tab(f);
        else if(IS("into")) paste_to(f);
        else if(IS("rename")) prompt(name,f);
        else if(IS("properties")) properties(i);
        else if(IS("with")) {
            GtkWidget *d=gtk_app_chooser_dialog_new(window,GTK_DIALOG_MODAL,f);
            g_object_set_data_full(G_OBJECT(d),"target",g_object_ref(f),g_object_unref);
            g_signal_connect(d,"response",G_CALLBACK(chosen),f);
            gtk_window_present(GTK_WINDOW(d));
        }
    }
}
static void action(GSimpleAction *a,GVariant *parameter,gpointer data) {
    command(g_action_get_name(G_ACTION(a)));
}
static GMenu *actions(const char *const *pairs) {
    GMenu *m=g_menu_new();
    while(*pairs) {
        const char *label=*pairs++,*name=*pairs++;
        g_autoptr(GSimpleAction) a=g_simple_action_new(name,NULL);
        g_signal_connect(a,"activate",G_CALLBACK(action),NULL);
        g_action_map_add_action(G_ACTION_MAP(window),G_ACTION(a));
        g_autofree char *id=g_strconcat("win.",name,NULL);
        g_menu_append(m,label,id);
    }
    return m;
}
#define ITEMS(...) actions((const char*[]){__VA_ARGS__,NULL})
static GtkWidget *menus(GtkWidget *parent) {
    g_autoptr(GMenu) registered=ITEMS("Tab","opentab","Paste","into","Delete","delete","All","all","Empty","empty","Properties","here","Terminal","termhere");
    g_autoptr(GMenu) main=ITEMS("New Tab","newtab","New Folder","folder","New File","file","Add / Remove Bookmark","bookmark","Open in Terminal","terminal");
    g_autoptr(GMenu) sort=ITEMS("Name","name","Largest First","size","Newest First","date");
    g_autoptr(GMenu) theme=ITEMS("System","system","Light","light","Dark","dark");
    g_autoptr(GMenu) view=ITEMS("Grid","grid","List","list","Toggle Hidden Files","hidden","Refresh","reload");
    g_menu_append_submenu(view,"Sort By",G_MENU_MODEL(sort));
    g_menu_append_submenu(view,"Appearance",G_MENU_MODEL(theme));
    g_menu_append_section(main,NULL,G_MENU_MODEL(view));
    g_autoptr(GMenu) edit=ITEMS("Open","open","Open With…","with","Cut","cut","Copy","copy","Paste","paste","Rename…","rename","Move to Trash","trash","Restore from Trash","restore");
    g_autoptr(GMenu) extra=ITEMS("Compress to ZIP","zip","Extract Here","extract","Properties","properties");
    g_menu_append_section(edit,NULL,G_MENU_MODEL(extra));
    g_menu_append_submenu(main,"Selection",G_MENU_MODEL(edit));
    menu=gtk_popover_menu_new_from_model(G_MENU_MODEL(edit));
    gtk_widget_set_parent(menu,parent);
    GtkWidget *w=gtk_menu_button_new();
    gtk_menu_button_set_icon_name(GTK_MENU_BUTTON(w),"open-menu-symbolic");
    gtk_menu_button_set_menu_model(GTK_MENU_BUTTON(w),G_MENU_MODEL(main));
    return w;
}
static gboolean key(GtkEventControllerKey *ctl,guint k,guint code,GdkModifierType state,gpointer data) {
    if(adw_application_window_get_visible_dialog(ADW_APPLICATION_WINDOW(window)) ||
       gtk_widget_get_visible(menu)) return FALSE;
    GtkWidget *focus=gtk_window_get_focus(window);
    gboolean editing=focus && (GTK_IS_EDITABLE(focus) ||
        gtk_widget_is_ancestor(focus,location) || gtk_widget_is_ancestor(focus,search));
    gboolean browsing=focus && (focus==active()->view || gtk_widget_is_ancestor(focus,active()->view));
    const char *cmd=NULL;
    k=gdk_keyval_to_lower(k);
    if(state&GDK_CONTROL_MASK) {
        switch(k) {
            case GDK_KEY_z:if(!editing)cmd="undo";break;
            case GDK_KEY_t:cmd="newtab";break;
            case GDK_KEY_w:cmd="close";break;
            case GDK_KEY_l:cmd="location";break;
            case GDK_KEY_f:cmd="search";break;
            case GDK_KEY_h:cmd="hidden";break;
            case GDK_KEY_d:cmd="bookmark";break;
            case GDK_KEY_1:cmd="grid";break;
            case GDK_KEY_2:cmd="list";break;
            case GDK_KEY_n:if(state&GDK_SHIFT_MASK)cmd="folder";break;
            case GDK_KEY_c:if(!editing)cmd="copy";break;
            case GDK_KEY_v:if(!editing)cmd="paste";break;
            case GDK_KEY_x:if(!editing)cmd="cut";break;
            case GDK_KEY_a:if(!editing)cmd="all";break;
        }
    } else if(state&GDK_ALT_MASK) {
        if(k==GDK_KEY_Left)cmd="back";
        if(k==GDK_KEY_Right)cmd="forward";
        if(k==GDK_KEY_Up)cmd="up";
        if(k==GDK_KEY_Return)cmd="properties";
    } else if(k==GDK_KEY_Escape)cmd="escape";
    else if(k==GDK_KEY_F5)cmd="reload";
    else if(browsing && k==GDK_KEY_Delete)cmd=(state&GDK_SHIFT_MASK)?"delete":"trash";
    else if(browsing && k==GDK_KEY_F2)cmd="rename";
    if(cmd) command(cmd);
    return cmd!=NULL;
}
static gboolean closing(GtkWindow *win,gpointer data) {
    if(jobs) { error_msg("Wait for the current file operation to finish before closing Files.");return TRUE; }
    clear_cut();
    g_signal_handlers_disconnect_by_func(monitor,sidebar,NULL);
    g_signal_handlers_disconnect_by_func(monitor,drive_gone,NULL);
    gtk_widget_unparent(menu);
    window=NULL;
    return FALSE;
}
static void activate(GApplication *app,gpointer data) {
    if(window) {gtk_window_present(window);return;}
    window=GTK_WINDOW(adw_application_window_new(GTK_APPLICATION(app)));
    gtk_window_set_title(window,"Files");
    gtk_window_set_default_size(window,1020,680);
    GtkWidget *layout=box(TRUE,0),*bar=gtk_window_handle_new(),*body=box(FALSE,0),*right=box(TRUE,0);
    overlay=ADW_TOAST_OVERLAY(adw_toast_overlay_new());
    adw_toast_overlay_set_child(overlay,layout);
    adw_application_window_set_content(ADW_APPLICATION_WINDOW(window),GTK_WIDGET(overlay));
    add(layout,bar);
    GtkWidget *header=box(FALSE,0),*nav=box(FALSE,4),*tools=box(FALSE,4);

    gtk_widget_set_margin_top(header,5);gtk_widget_set_margin_bottom(header,5);
    gtk_window_handle_set_child(GTK_WINDOW_HANDLE(bar),header);
    add(header,nav);
    gtk_widget_set_hexpand(nav,FALSE);
    add(nav,gtk_window_controls_new(GTK_PACK_START));
    back=button("go-previous-symbolic","Back","back");
    forward=button("go-next-symbolic","Forward","forward");
    add(nav,back);add(nav,forward);add(nav,button("go-up-symbolic","Parent folder","up"));
    gtk_widget_set_margin_start(back,6);
    location=gtk_entry_new();
    gtk_entry_set_icon_from_icon_name(GTK_ENTRY(location),GTK_ENTRY_ICON_PRIMARY,"folder-symbolic");
    gtk_widget_set_hexpand(location,TRUE);
    gtk_editable_set_width_chars(GTK_EDITABLE(location),26);
    g_signal_connect(location,"activate",G_CALLBACK(entered),NULL);
    path_stack=gtk_stack_new();crumbs=box(FALSE,1);
    gtk_widget_set_hexpand(path_stack,TRUE);
    gtk_widget_add_css_class(crumbs,"card");
    add(crumbs,button("document-edit-symbolic","Edit location (Ctrl+L)","location"));
    gtk_stack_add_child(GTK_STACK(path_stack),location);gtk_stack_add_child(GTK_STACK(path_stack),crumbs);
    add(header,path_stack);add(header,tools);
    add(tools,button("system-search-symbolic","Search this folder","search"));
    add(tools,grid_btn=button("view-grid-symbolic","Grid","grid"));
    add(tools,list_btn=button("view-list-symbolic","List","list"));
    add(tools,menus(right));
    add(tools,gtk_window_controls_new(GTK_PACK_END));
    gtk_widget_set_margin_start(tools,6);gtk_widget_set_margin_end(tools,6);
    add(layout,body); gtk_widget_set_vexpand(body,TRUE);
    side=gtk_scrolled_window_new();
    // Children expand within their row, never into the file pane.
    gtk_widget_set_hexpand(side,FALSE);
    gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(side),GTK_POLICY_NEVER,GTK_POLICY_AUTOMATIC);
    gtk_widget_set_size_request(side,206,-1);
    g_autoptr(GtkSizeGroup) widths=gtk_size_group_new(GTK_SIZE_GROUP_HORIZONTAL);
    gtk_size_group_add_widget(widths,nav);gtk_size_group_add_widget(widths,side);
    gtk_widget_add_css_class(side,"sidebar");
    places=box(TRUE,5); margin(places,10);
    gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(side),places);
    add(body,side); add(body,gtk_separator_new(GTK_ORIENTATION_VERTICAL)); add(body,right);
    gtk_widget_set_hexpand(right,TRUE);
    search=gtk_search_entry_new();
    margin(search,8); add(right,search);
    g_signal_connect(search,"changed",G_CALLBACK(changed),NULL);
    trash_bar=box(FALSE,8);
    margin(trash_bar,8);
    GtkWidget *trash_label=gtk_label_new("Trash");
    gtk_widget_add_css_class(trash_label,"heading");
    gtk_widget_set_hexpand(trash_label,TRUE);
    gtk_label_set_xalign(GTK_LABEL(trash_label),0);
    add(trash_bar,trash_label);
    GtkWidget *restore=gtk_button_new_with_label("Restore Selected");
    g_signal_connect(restore,"clicked",G_CALLBACK(clicked),"restore");
    add(trash_bar,restore);
    empty_button=gtk_button_new_with_label("Empty Trash…");
    gtk_widget_add_css_class(empty_button,"destructive-action");
    g_signal_connect(empty_button,"clicked",G_CALLBACK(clicked),"empty");
    add(trash_bar,empty_button);
    add(right,trash_bar);
    tabs=GTK_NOTEBOOK(gtk_notebook_new());
    gtk_notebook_set_scrollable(tabs,TRUE);
    gtk_notebook_set_show_border(tabs,FALSE);
    gtk_notebook_set_action_widget(tabs,button("tab-new-symbolic","New tab","newtab"),GTK_PACK_END);
    gtk_widget_set_vexpand(GTK_WIDGET(tabs),TRUE);
    add(right,GTK_WIDGET(tabs));
    progress_row=box(FALSE,8);margin(progress_row,6);
    progress=gtk_progress_bar_new();
    gtk_progress_bar_set_show_text(GTK_PROGRESS_BAR(progress),TRUE);
    gtk_widget_set_hexpand(progress,TRUE);
    add(progress_row,progress);add(progress_row,button("process-stop-symbolic","Cancel operation","cancel"));
    gtk_widget_set_visible(progress_row,FALSE);add(right,progress_row);
    GtkWidget *footer=box(FALSE,6);add(right,footer);
    status=gtk_label_new(NULL);gtk_widget_set_hexpand(status,TRUE);
    gtk_label_set_ellipsize(GTK_LABEL(status),PANGO_ELLIPSIZE_END);
    gtk_widget_add_css_class(status,"dim-label");
    gtk_widget_add_css_class(status,"caption");
    margin(status,6); add(footer,status);
    undo_button=gtk_button_new_with_label("Undo Trash");
    g_signal_connect(undo_button,"clicked",G_CALLBACK(clicked),"undo");
    gtk_widget_set_visible(undo_button,FALSE);add(footer,undo_button);
    g_signal_connect_after(tabs,"switch-page",G_CALLBACK(switched),NULL);
    GtkEventController *keys=gtk_event_controller_key_new();
    gtk_event_controller_set_propagation_phase(keys,GTK_PHASE_CAPTURE);
    g_signal_connect(keys,"key-pressed",G_CALLBACK(key),NULL);
    gtk_widget_add_controller(GTK_WIDGET(window),keys);
    g_signal_connect(window,"close-request",G_CALLBACK(closing),NULL);
    g_signal_connect(monitor,"mount-removed",G_CALLBACK(drive_gone),NULL);
    const char *events[]={"volume-added","volume-removed","mount-added","mount-removed",NULL};
    for(int j=0;events[j];j++)g_signal_connect(monitor,events[j],G_CALLBACK(sidebar),NULL);
    sidebar();
    g_autoptr(GFile) home=g_file_new_for_path(g_get_home_dir());
    new_tab(home);
    gtk_window_present(window);

    gtk_widget_grab_focus(active()->view);
}
static void opened(GApplication *app,GFile **files,int n,const char *hint,gpointer data) {
    gboolean fresh=!window;
    activate(app,NULL);
    for(int j=0;j<n;j++)
        if(!j && fresh) open_file(files[j]);
        else new_tab(files[j]);
}
static gboolean test_ui(gpointer data) {
    Tab *t=active();
    if(gtk_directory_list_is_loading(t->dir)) return G_SOURCE_CONTINUE;
    g_assert_null(gtk_directory_list_get_error(t->dir));
    int width=gtk_widget_get_width(side);
    g_print("sidebar width %d, window %d, tab label %d\n",width,
        gtk_widget_get_width(GTK_WIDGET(window)),gtk_widget_get_width(t->title));
    g_assert_cmpint(width,>=,175);
    g_assert_cmpint(width,<=,230);
    g_assert_false(gtk_notebook_get_show_tabs(tabs));
    graphene_point_t a,b;
    g_assert_true(gtk_widget_compute_point(path_stack,GTK_WIDGET(window),&GRAPHENE_POINT_INIT(0,0),&a));
    g_assert_true(gtk_widget_compute_point(side,GTK_WIDGET(window),&GRAPHENE_POINT_INIT(0,0),&b));
    g_print("Address %.1f, divider %.1f\n",a.x,b.x+width);
    g_assert_cmpfloat(ABS(a.x-b.x-width),<=,4.0);
    g_assert_false(gtk_widget_get_visible(trash_bar));
    command("list"); command("grid"); command("hidden"); command("date");
    command("search"); command("escape"); command("newtab");
    g_assert_cmpint(gtk_notebook_get_n_pages(tabs),==,2);
    command("up"); command("back");
    g_autoptr(GFile) trash=g_file_new_for_uri("trash:///");
    navigate(active(),trash,TRUE);
    g_assert_true(gtk_widget_get_visible(trash_bar));
    command("empty");
    AdwDialog *dialog=adw_application_window_get_visible_dialog(ADW_APPLICATION_WINDOW(window));
    g_assert_true(ADW_IS_ALERT_DIALOG(dialog));
    g_assert_cmpstr(adw_alert_dialog_get_default_response(ADW_ALERT_DIALOG(dialog)),==,"cancel");
    adw_dialog_force_close(dialog);
    g_assert_cmpint(jobs,==,0);
    command("close");
    g_assert_false(gtk_widget_get_visible(trash_bar));
    g_assert_true(active()==t);
    gtk_window_close(window);
    return G_SOURCE_REMOVE;
}
static void test_copy(void) {
    g_autofree char *tmp=g_dir_make_tmp("files-test-XXXXXX",NULL);
    g_autoptr(GFile) root=g_file_new_for_path(tmp),src=g_file_get_child(root,"sample"),dir=g_file_get_child(root,"out"),dst=g_file_get_child(dir,"sample");
    g_assert_true(g_file_set_contents(g_file_peek_path(src),"hello",-1,NULL));
    g_assert_true(g_file_make_directory(dir,NULL,NULL));
    GError *e=NULL;
    cancel_job=g_cancellable_new();
    Batch batch={.policy=SKIP};
    g_assert_true(transfer_item(&batch,src,dir,"sample",FALSE,&e));
    g_assert_false(transfer_item(&batch,src,dir,"sample",TRUE,&e));
    g_assert_no_error(e);
    batch.policy=BOTH;
    g_assert_true(transfer_item(&batch,src,dir,"sample",FALSE,&e));
    g_autoptr(GFile) other=g_file_get_child(dir,"sample (copy)");
    g_assert_true(g_file_delete(other,NULL,&e));
    g_assert_true(transfer_item(&batch,src,root,"sample",FALSE,&e));
    g_autoptr(GFile) dup=g_file_get_child(root,"sample (copy)");
    g_assert_true(g_file_delete(dup,NULL,&e));
    g_assert_false(transfer_item(&batch,dir,dir,"out",FALSE,&e));
    g_assert_error(e,G_IO_ERROR,G_IO_ERROR_FAILED);
    g_clear_error(&e);
    g_assert_true(g_file_delete(dst,NULL,NULL));
    g_assert_true(transfer_item(&batch,src,dir,"sample",TRUE,&e));
    g_autoptr(GFile) sub=g_file_get_child(root,"sub"),tree=g_file_get_child(sub,"out");
    g_assert_true(g_file_make_directory(sub,NULL,&e));
    g_assert_true(transfer_item(&batch,dir,sub,"out",FALSE,&e));
    g_autoptr(GFile) nested=g_file_get_child(tree,"sample");
    g_autofree char *contents=NULL;
    g_assert_true(g_file_get_contents(g_file_peek_path(nested),&contents,NULL,&e));
    g_assert_cmpstr(contents,==,"hello");
    g_autoptr(GFile) link=g_file_get_child(tree,"shortcut");
    g_assert_true(g_file_make_symbolic_link(link,g_file_peek_path(dir),NULL,&e));
    g_assert_true(remove_tree(sub,NULL,&e));
    g_assert_true(g_file_query_exists(dst,NULL));
    g_cancellable_cancel(cancel_job);
    g_assert_false(copy_tree(dst,src,cancel_job,&e));
    g_assert_error(e,G_IO_ERROR,G_IO_ERROR_CANCELLED);
    g_clear_error(&e);g_clear_object(&cancel_job);
    g_assert_false(g_file_query_exists(src,NULL));
    g_file_delete(dst,NULL,NULL); g_file_delete(dir,NULL,NULL); g_file_delete(root,NULL,NULL);
}
int main(int argc,char **argv) {
    testing=argc==2 && !strcmp(argv[1],"--self-test");
    prefs=g_key_file_new();
    config=g_build_filename(g_get_user_config_dir(),"aliasaf-files.ini",NULL);
    if(testing) {argc=1;test_copy();g_timeout_add(450,test_ui,NULL);}
    else {
        g_mkdir_with_parents(g_get_user_config_dir(),0700);
        g_key_file_load_from_file(prefs,config,0,NULL);
    }
    hidden=g_key_file_get_boolean(prefs,"View","hidden",NULL);
    list=g_key_file_get_boolean(prefs,"View","list",NULL);
    order=g_key_file_get_integer(prefs,"View","sort",NULL);
    g_set_application_name("Files");
    g_autoptr(AdwApplication) app=adw_application_new("io.github.aliasaf_web.Files",G_APPLICATION_HANDLES_OPEN|(testing?G_APPLICATION_NON_UNIQUE:0));
    monitor=g_volume_monitor_get();
    g_signal_connect(app,"activate",G_CALLBACK(activate),NULL);
    g_signal_connect(app,"open",G_CALLBACK(opened),NULL);
    adw_init();
    adw_style_manager_set_color_scheme(adw_style_manager_get_default(),g_key_file_get_integer(prefs,"View","scheme",NULL));
    return g_application_run(G_APPLICATION(app),argc,argv);
}
