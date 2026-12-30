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
    char *query, *raw_query;
} Tab;

static GtkWindow *window;
static GtkNotebook *tabs;
static GtkWidget *location, *search, *places, *status, *menu, *back, *forward, *side, *trash_bar, *empty_button;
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
    g_autofree char *s=g_utf8_collate_key_for_filename(g_file_info_get_display_name(x),-1);
    g_autofree char *v=g_utf8_collate_key_for_filename(g_file_info_get_display_name(y),-1);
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
static void summary(Tab *t) {
    if(active()!=t) return;
    const GError *e=gtk_directory_list_get_error(t->dir);
    g_autoptr(GtkBitset) s=gtk_selection_model_get_selection(GTK_SELECTION_MODEL(t->selection));
    guint n=g_list_model_get_n_items(G_LIST_MODEL(t->selection)),k=gtk_bitset_get_size(s);
    g_autofree char *str=g_strdup_printf("%u %s   ·   %u selected%s",n,n==1?"item":"items",k,jobs?"   ·   Working…":"");
    gtk_label_set_text(GTK_LABEL(status),e?e->message:gtk_directory_list_is_loading(t->dir)?"Loading…":str);
}
static void sync_bar(Tab *t) {
    syncing=TRUE;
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
        gdk_pixbuf_new_from_stream_at_scale_async(G_INPUT_STREAM(s),size,size,TRUE,NULL,thumbnail,img);
    } else g_object_unref(img);
}
static void popup(GtkGestureClick *g,int count,double x,double y,gpointer data) {
    GtkListItem *it=data;
    if(it) {
        GtkSelectionModel *m=GTK_SELECTION_MODEL(active()->selection);
        guint k=gtk_list_item_get_position(it);
        if(!gtk_selection_model_is_selected(m,k)) gtk_selection_model_select_item(m,k,TRUE);
    }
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
    context(b,it);
    destination(b,it);
    GtkDragSource *s=gtk_drag_source_new();
    gtk_drag_source_set_actions(s,GDK_ACTION_COPY);
    g_signal_connect(s,"prepare",G_CALLBACK(drag),it);
    gtk_widget_add_controller(b,GTK_EVENT_CONTROLLER(s));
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
    g_object_set_data(G_OBJECT(img),"source",f);
    const char *type=g_file_info_get_content_type(i);
    if(type && g_str_has_prefix(type,"image/") && g_file_is_native(f) &&
       g_file_info_get_file_type(i)==G_FILE_TYPE_REGULAR && g_file_info_get_size(i)<32*1024*1024)
        g_file_read_async(f,G_PRIORITY_LOW,NULL,stream_ready,g_object_ref(img));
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
    g_free(t->raw_query);
    g_free(t);
}
static void close_tab(GtkWidget *w,Tab *t) {
    if(gtk_notebook_get_n_pages(tabs)==1) gtk_window_close(window);
    else gtk_notebook_remove_page(tabs,gtk_notebook_page_num(tabs,t->page));
}
static void new_tab(GFile *f) {
    Tab *t=g_new0(Tab,1);
    t->history=g_ptr_array_new_with_free_func(g_object_unref);
    t->dir=gtk_directory_list_new("standard::*,time::modified,trash::orig-path,unix::mode",NULL);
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
    g_signal_connect_swapped(t->dir,"notify::loading",G_CALLBACK(summary),t);
    int page=gtk_notebook_append_page(tabs,t->page,label);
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
    open_file(f);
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

/* Each batch holds its own source and destination references across tab changes. */
typedef struct { GPtrArray *files; GFile *dest; const char *op; } Batch;
static void batch_free(gpointer p) {
    Batch *b=p;
    g_ptr_array_unref(b->files);
    g_object_unref(b->dest);
    g_free(b);
}
static gboolean copy_tree(GFile *src,GFile *dst,GError **err) {
    if(g_file_query_file_type(src,G_FILE_QUERY_INFO_NOFOLLOW_SYMLINKS,NULL)!=G_FILE_TYPE_DIRECTORY)
        return g_file_copy(src,dst,G_FILE_COPY_NOFOLLOW_SYMLINKS,NULL,NULL,NULL,err);
    if(!g_file_make_directory(dst,NULL,err)) return FALSE;
    g_autoptr(GFileEnumerator) en=g_file_enumerate_children(src,"standard::name",G_FILE_QUERY_INFO_NOFOLLOW_SYMLINKS,NULL,err);
    if(!en) return FALSE;
    for(;;) {
        g_autoptr(GFileInfo) i=g_file_enumerator_next_file(en,NULL,err);
        if(!i) return !*err;
        g_autoptr(GFile) child=g_file_enumerator_get_child(en,i);
        g_autoptr(GFile) out=g_file_get_child(dst,g_file_info_get_name(i));
        if(!copy_tree(child,out,err)) return FALSE;
    }
}
static gboolean transfer(GFile *src,GFile *dest,gboolean move,GError **err) {
    g_autofree char *name=g_file_get_basename(src);
    if(!name || !strcmp(name,"/")) {
        g_set_error_literal(err,G_IO_ERROR,G_IO_ERROR_FAILED,"Select a file or subfolder.");
        return FALSE;
    }
    g_autoptr(GFile) dst=g_file_get_child(dest,name);
    if(g_file_equal(src,dst) || g_file_has_prefix(dest,src)) goto invalid;
    if(g_file_is_native(src) && g_file_is_native(dest) && !g_file_query_exists(dst,NULL)) {
        g_autofree char *a=realpath(g_file_peek_path(src),NULL),*b=realpath(g_file_peek_path(dest),NULL);
        if(a && b) {
            g_autoptr(GFile) from=g_file_new_for_path(a),to=g_file_new_for_path(b);
            if(g_file_equal(from,to)||g_file_has_prefix(to,from)) goto invalid;
        }
    }
    if(move) return g_file_move(src,dst,G_FILE_COPY_NOFOLLOW_SYMLINKS,NULL,NULL,NULL,err);
    return copy_tree(src,dst,err);
invalid:
    g_set_error_literal(err,G_IO_ERROR,G_IO_ERROR_FAILED,"Choose a different destination outside the source folder.");
    return FALSE;
}
static void work(GTask *task,gpointer source,gpointer data,GCancellable *cancel) {
    Batch *b=data;
    GError *e=NULL;
    if(!strcmp(b->op,"empty")) {
        // Collect top-level Trash entries first. GVfs handles trashed trees.
        // Neither the active tab nor any user-supplied path is a deletion target.
        g_autoptr(GFile) root=g_file_new_for_uri("trash:///");
        g_autoptr(GFileEnumerator) en=g_file_enumerate_children(root,"standard::name",
            G_FILE_QUERY_INFO_NOFOLLOW_SYMLINKS,NULL,&e);
        while(en) {
            g_autoptr(GFileInfo) i=g_file_enumerator_next_file(en,NULL,&e);
            if(!i) break;
            g_ptr_array_add(b->files,g_file_enumerator_get_child(en,i));
        }
        if(e) {g_task_return_error(task,e);return;}
    }
    for(guint j=0;j<b->files->len;j++) {
        GFile *f=b->files->pdata[j];
        if(!strcmp(b->op,"empty")) g_file_delete(f,NULL,&e);
        else if(!strcmp(b->op,"trash")) g_file_trash(f,NULL,&e);
        else if(!strcmp(b->op,"restore")) {
            g_autoptr(GFileInfo) i=g_file_query_info(f,"trash::orig-path",0,NULL,&e);
            const char *path=i?g_file_info_get_attribute_byte_string(i,"trash::orig-path"):NULL;
            if(path) {
                g_autoptr(GFile) out=g_file_new_for_path(path);
                g_file_move(f,out,G_FILE_COPY_NOFOLLOW_SYMLINKS,NULL,NULL,NULL,&e);
            } else if(!e) g_set_error_literal(&e,G_IO_ERROR,G_IO_ERROR_FAILED,"Select an item at the top level of Trash.");
        } else transfer(f,b->dest,!strcmp(b->op,"move"),&e);
        if(e) { g_task_return_error(task,e); return; }
    }
    g_task_return_boolean(task,TRUE);
}
static void busy(int delta) {
    jobs+=delta;
    gtk_widget_set_sensitive(empty_button,jobs==0);
    summary(active());
}
static void done(GObject *o,GAsyncResult *res,gpointer data) {
    GError *e=NULL;
    g_task_propagate_boolean(G_TASK(res),&e);
    busy(-1); refresh(); report(e);
}
static void run_batch(const char *op,GPtrArray *files,GFile *dest) {
    Batch *b=g_new0(Batch,1);
    b->op=op; b->files=g_ptr_array_ref(files); b->dest=g_object_ref(dest);
    g_autoptr(GTask) task=g_task_new(NULL,NULL,done,NULL);
    g_task_set_task_data(task,b,batch_free);
    busy(1);
    g_task_run_in_thread(task,work);
}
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
    receive(value,i&&folder(i)?file_of(i):current(active()),FALSE);
    return TRUE;
}
static GdkContentProvider *cut_provider;
static void paste(GObject *o,GAsyncResult *res,gpointer data) {
    g_autoptr(GFile) dest=data;
    GError *e=NULL;
    GdkClipboard *cb=GDK_CLIPBOARD(o);
    const GValue *v=gdk_clipboard_read_value_finish(cb,res,&e);
    gboolean cut=cut_provider && cut_provider==gdk_clipboard_get_content(cb);
    if(v) receive(v,dest,cut);
    if(cut) { gdk_clipboard_set_content(cb,NULL); g_clear_object(&cut_provider); }
    busy(-1);
    report(e);
}
static void completed(GObject *o,GAsyncResult *res,gpointer data) {
    GError *e=NULL;
    if(!g_subprocess_wait_check_finish(G_SUBPROCESS(o),res,&e)) {
        error_msg("Archive operation failed. Check the file and available space. Partial output may remain.");
        g_clear_error(&e);
    }
    busy(-1); refresh();
}
static void archive_files(GPtrArray *items,GFile *dir,gboolean extract) {
    if(!g_file_is_native(dir)) { error_msg("Archives require a local folder."); return; }
    g_autoptr(GPtrArray) args=g_ptr_array_new_with_free_func(g_free);
    g_ptr_array_add(args,g_strdup("bsdtar"));
    GError *e=NULL;
    GFileInfo *first=items->pdata[0];
    g_autofree char *base=g_strconcat(g_file_info_get_name(first),extract?".extracted":".zip",NULL);
    g_autoptr(GFile) out=g_file_get_child(dir,base);
    g_autoptr(GSubprocessLauncher) l=g_subprocess_launcher_new(G_SUBPROCESS_FLAGS_NONE);
    if(extract) {
        if(!g_file_make_directory(out,NULL,&e)) {report(e);return;}
        g_subprocess_launcher_set_cwd(l,g_file_peek_path(out));
        g_ptr_array_add(args,g_strdup("-xf"));
        g_ptr_array_add(args,g_file_get_path(file_of(first)));
    } else {
        g_autoptr(GFileOutputStream) s=g_file_create(out,G_FILE_CREATE_PRIVATE,NULL,&e);
        if(!s) {report(e);return;}
        g_subprocess_launcher_set_cwd(l,g_file_peek_path(dir));
        g_ptr_array_add(args,g_strdup("--format=zip"));
        g_ptr_array_add(args,g_strdup("-cf"));
        g_ptr_array_add(args,g_file_get_path(out));
        g_ptr_array_add(args,g_strdup("--"));
        for(guint j=0;j<items->len;j++)
            g_ptr_array_add(args,g_strconcat("./",g_file_info_get_name(items->pdata[j]),NULL));
    }
    g_ptr_array_add(args,NULL);
    g_autoptr(GSubprocess) proc=g_subprocess_launcher_spawnv(l,(const char *const*)args->pdata,&e);
    if(proc) { busy(1); g_subprocess_wait_check_async(proc,NULL,completed,NULL); }
    report(e);
}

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
    report(e); refresh();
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
    const char *v=gtk_editable_get_text(GTK_EDITABLE(adw_alert_dialog_get_extra_child(d)));
    if(strlen(v)!=3 || strspn(v,"01234567")!=3) { error_msg("Use three octal digits, for example 644."); return; }
    GError *e=NULL;
    g_file_set_attribute_uint32(data,"unix::mode",strtoul(v,NULL,8),G_FILE_QUERY_INFO_NOFOLLOW_SYMLINKS,NULL,&e);
    report(e); refresh();
}
static void properties(GFileInfo *i) {
    GFile *f=file_of(i);
    g_autofree char *path=g_file_get_parse_name(f),*size=g_format_size(g_file_info_get_size(i));
    g_autofree char *desc=g_strdup_printf("%s\n%s\n%s",path,g_file_info_get_content_type(i),folder(i)?"Folder":size);
    AdwAlertDialog *d=ADW_ALERT_DIALOG(adw_alert_dialog_new("Properties",desc));
    adw_alert_dialog_add_response(d,"close","Close");
    guint mode=g_file_info_get_attribute_uint32(i,"unix::mode");
    if(g_file_is_native(f) && !g_file_info_get_is_symlink(i) && mode && !(mode&07000)) {
        GtkWidget *w=adw_entry_row_new();
        adw_preferences_row_set_title(ADW_PREFERENCES_ROW(w),"Permissions (octal)");
        char buf[5];
        g_snprintf(buf,sizeof buf,"%03o",mode&0777);
        gtk_editable_set_text(GTK_EDITABLE(w),buf);
        adw_alert_dialog_set_extra_child(d,w);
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
    report(e);
}
static void eject(GtkWidget *w,GMount *mount) {
    g_autoptr(GMountOperation) op=gtk_mount_operation_new(window);
    if(g_mount_can_eject(mount))
        g_mount_eject_with_operation(mount,0,op,NULL,unmounted,GINT_TO_POINTER(1));
    else g_mount_unmount_with_operation(mount,0,op,NULL,unmounted,NULL);
}
static void mounted(GObject *obj,GAsyncResult *res,gpointer data) {
    GError *e=NULL;
    if(g_volume_mount_finish(G_VOLUME(obj),res,&e)) {
        g_autoptr(GMount) m=g_volume_get_mount(G_VOLUME(obj));
        if(m) {g_autoptr(GFile) root=g_mount_get_root(m); go(NULL,root);}
    }
    report(e);
}
static void mount_drive(GtkWidget *w,GVolume *v) {
    g_autoptr(GMountOperation) op=gtk_mount_operation_new(window);
    g_volume_mount(v,0,op,NULL,mounted,NULL);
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
    if(IS("empty")) ask_empty();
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
        gtk_widget_grab_focus(location);
        gtk_editable_select_region(GTK_EDITABLE(location),0,-1);
    } else if(IS("search")) {
        if(!t->query) t->query=g_strdup("");
        gtk_widget_set_visible(search,TRUE);
        gtk_widget_grab_focus(search);
    } else if(IS("escape")) {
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
        save();
    } else if(IS("system")||IS("light")||IS("dark")) {
        int scheme=IS("system")?ADW_COLOR_SCHEME_DEFAULT:IS("dark")?ADW_COLOR_SCHEME_FORCE_DARK:ADW_COLOR_SCHEME_FORCE_LIGHT;
        adw_style_manager_set_color_scheme(adw_style_manager_get_default(),scheme);
        g_key_file_set_integer(prefs,"View","scheme",scheme); save();
    } else if(IS("folder")||IS("file")) prompt(name,dir);
    else if(IS("paste")) {
        busy(1);
        gdk_clipboard_read_value_async(cb,GDK_TYPE_FILE_LIST,0,NULL,paste,g_object_ref(dir));
    }
    else if(IS("terminal")) {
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
            g_autoptr(GdkContentProvider) p=provider(a);
            g_clear_object(&cut_provider);
            if(IS("cut")) cut_provider=g_object_ref(p);
            gdk_clipboard_set_content(cb,p);
        } else if(IS("trash")||IS("restore")) {
            g_autoptr(GPtrArray) files=g_ptr_array_new_with_free_func(g_object_unref);
            for(guint j=0;j<a->len;j++) g_ptr_array_add(files,g_object_ref(file_of(a->pdata[j])));
            run_batch(IS("trash")?"trash":"restore",files,dir);
        } else if(IS("zip")) archive_files(a,dir,FALSE);
        else if(a->len!=1) error_msg("Select just one item.");
        else if(IS("extract")) archive_files(a,dir,TRUE);
        else if(IS("open")) open_file(f);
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
    else if(browsing && k==GDK_KEY_Delete)cmd="trash";
    else if(browsing && k==GDK_KEY_F2)cmd="rename";
    if(cmd) command(cmd);
    return cmd!=NULL;
}
static gboolean closing(GtkWindow *win,gpointer data) {
    if(jobs) { error_msg("Wait for the current file operation to finish before closing Files.");return TRUE; }
    g_signal_handlers_disconnect_by_func(monitor,sidebar,NULL);
    gtk_widget_unparent(menu);
    window=NULL;
    return FALSE;
}
static void activate(GApplication *app,gpointer data) {
    if(window) {gtk_window_present(window);return;}
    window=GTK_WINDOW(adw_application_window_new(GTK_APPLICATION(app)));
    gtk_window_set_title(window,"Files");
    gtk_window_set_default_size(window,1020,680);
    GtkWidget *layout=box(TRUE,0),*bar=adw_header_bar_new(),*body=box(FALSE,0),*right=box(TRUE,0);
    adw_application_window_set_content(ADW_APPLICATION_WINDOW(window),layout);
    add(layout,bar);
    back=button("go-previous-symbolic","Back","back");
    forward=button("go-next-symbolic","Forward","forward");
    adw_header_bar_pack_start(ADW_HEADER_BAR(bar),back);
    adw_header_bar_pack_start(ADW_HEADER_BAR(bar),forward);
    adw_header_bar_pack_start(ADW_HEADER_BAR(bar),button("go-up-symbolic","Parent folder","up"));
    location=gtk_entry_new();
    gtk_entry_set_icon_from_icon_name(GTK_ENTRY(location),GTK_ENTRY_ICON_PRIMARY,"folder-symbolic");
    gtk_widget_set_hexpand(location,TRUE);
    gtk_editable_set_width_chars(GTK_EDITABLE(location),26);
    g_signal_connect(location,"activate",G_CALLBACK(entered),NULL);
    adw_header_bar_set_title_widget(ADW_HEADER_BAR(bar),location);
    adw_header_bar_pack_end(ADW_HEADER_BAR(bar),menus(right));
    adw_header_bar_pack_end(ADW_HEADER_BAR(bar),button("view-list-symbolic","List","list"));
    adw_header_bar_pack_end(ADW_HEADER_BAR(bar),button("view-grid-symbolic","Grid","grid"));
    adw_header_bar_pack_end(ADW_HEADER_BAR(bar),button("system-search-symbolic","Search this folder","search"));
    add(layout,body); gtk_widget_set_vexpand(body,TRUE);
    side=gtk_scrolled_window_new();
    // Children expand within their row, never into the file pane.
    gtk_widget_set_hexpand(side,FALSE);
    gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(side),GTK_POLICY_NEVER,GTK_POLICY_AUTOMATIC);
    gtk_widget_set_size_request(side,196,-1);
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
    status=gtk_label_new(NULL);
    gtk_label_set_ellipsize(GTK_LABEL(status),PANGO_ELLIPSIZE_END);
    gtk_widget_add_css_class(status,"dim-label");
    gtk_widget_add_css_class(status,"caption");
    margin(status,6); add(right,status);
    g_signal_connect_after(tabs,"switch-page",G_CALLBACK(switched),NULL);
    GtkEventController *keys=gtk_event_controller_key_new();
    gtk_event_controller_set_propagation_phase(keys,GTK_PHASE_CAPTURE);
    g_signal_connect(keys,"key-pressed",G_CALLBACK(key),NULL);
    gtk_widget_add_controller(GTK_WIDGET(window),keys);
    g_signal_connect(window,"close-request",G_CALLBACK(closing),NULL);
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
    g_assert_cmpint(gtk_widget_get_width(t->title),>=,90);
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
    g_assert_true(transfer(src,dir,FALSE,&e));
    g_assert_false(transfer(src,dir,TRUE,&e));
    g_assert_error(e,G_IO_ERROR,G_IO_ERROR_EXISTS);
    g_clear_error(&e);
    g_assert_true(g_file_delete(dst,NULL,NULL));
    g_assert_true(transfer(src,dir,TRUE,&e));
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
