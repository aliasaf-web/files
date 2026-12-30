typedef struct {
    GFile *dir,*out;
    GPtrArray *items;
    gboolean extract;
} Archive;
static void free_archive(gpointer p) {
    Archive *a=p;g_object_unref(a->dir);g_object_unref(a->out);g_ptr_array_unref(a->items);g_free(a);
}
static void archive_worker(GTask *task,gpointer o,gpointer data,GCancellable *c) {
    Archive *a=data;
    g_autoptr(GPtrArray) args=g_ptr_array_new_with_free_func(g_free);
    g_ptr_array_add(args,g_strdup("bsdtar"));
    GError *e=NULL;
    g_autofree char *tmp=g_build_filename(g_file_peek_path(a->dir),".files-XXXXXX",NULL);
    if(!g_mkdtemp(tmp)) {g_task_return_new_error(task,G_IO_ERROR,G_IO_ERROR_FAILED,"%s",g_strerror(errno));return;}
    g_autoptr(GFile) stage=g_file_new_for_path(tmp),item=g_file_get_child(stage,"output");
    g_autoptr(GSubprocessLauncher) l=g_subprocess_launcher_new(G_SUBPROCESS_FLAGS_NONE);
    if(a->extract) {
        g_file_make_directory(item,c,&e);
        g_subprocess_launcher_set_cwd(l,g_file_peek_path(item));
        g_ptr_array_add(args,g_strdup("-xf"));
        g_ptr_array_add(args,g_file_get_path(file_of(a->items->pdata[0])));
    } else {
        g_subprocess_launcher_set_cwd(l,g_file_peek_path(a->dir));
        g_ptr_array_add(args,g_strdup("--format=zip"));
        g_ptr_array_add(args,g_strdup("-cf"));
        g_ptr_array_add(args,g_file_get_path(item));
        g_ptr_array_add(args,g_strdup("--"));
        for(guint j=0;j<a->items->len;j++)
            g_ptr_array_add(args,g_strconcat("./",g_file_info_get_name(a->items->pdata[j]),NULL));
    }
    g_ptr_array_add(args,NULL);
    g_autoptr(GSubprocess) proc=e?NULL:g_subprocess_launcher_spawnv(l,(const char *const*)args->pdata,&e);
    if(proc && !g_subprocess_wait_check(proc,c,&e) && g_cancellable_is_cancelled(c)) {
        g_subprocess_force_exit(proc);g_subprocess_wait(proc,NULL,NULL);
    }
    if(!e) g_file_move(item,a->out,G_FILE_COPY_NO_FALLBACK_FOR_MOVE,c,NULL,NULL,&e);
    g_autoptr(GError) cleanup=NULL;
    remove_tree(stage,NULL,&cleanup);
    if(e)g_task_return_error(task,e);
    else g_task_return_boolean(task,TRUE);
}
static void archive_done(GObject *o,GAsyncResult *res,gpointer data) {
    GError *e=NULL;
    g_task_propagate_boolean(G_TASK(res),&e);
    busy(-1);
    if(g_error_matches(e,G_IO_ERROR,G_IO_ERROR_CANCELLED)) {notice("Archive cancelled");g_clear_error(&e);}
    else if(e)report(e);
    else notice("Archive operation complete");
}
static void start_archive(GPtrArray *items,GFile *dir,const char *name,gboolean extract) {
    if(jobs){notice("An operation is in progress.");return;}
    if(!*name || strchr(name,'/') || !strcmp(name,".") || !strcmp(name,"..")) {error_msg("Invalid archive name.");return;}
    Archive *a=g_new0(Archive,1);
    a->dir=g_object_ref(dir);a->out=g_file_get_child(dir,name);a->items=g_ptr_array_ref(items);a->extract=extract;
    busy(1);
    g_autoptr(GTask) t=g_task_new(NULL,cancel_job,archive_done,NULL);
    g_task_set_task_data(t,a,free_archive);
    g_task_run_in_thread(t,archive_worker);
}
static void zip_named(AdwAlertDialog *d,const char *r,GPtrArray *items) {
    if(strcmp(r,"ok"))return;
    const char *s=gtk_editable_get_text(GTK_EDITABLE(adw_alert_dialog_get_extra_child(d)));
    if(!*s) return;
    g_autofree char *name=g_str_has_suffix(s,".zip")?g_strdup(s):g_strconcat(s,".zip",NULL);
    g_autoptr(GFile) dir=g_file_get_parent(file_of(items->pdata[0]));
    start_archive(items,dir,name,FALSE);
}
static void archive_files(GPtrArray *items,GFile *dir,gboolean extract) {
    if(!g_file_is_native(dir)) { error_msg("Archives require a local folder."); return; }
    g_autofree char *name=g_strconcat(g_file_info_get_name(items->pdata[0]),extract?".extracted":".zip",NULL);
    if(extract){start_archive(items,dir,name,TRUE);return;}
    AdwAlertDialog *d=ADW_ALERT_DIALOG(adw_alert_dialog_new("Compress to ZIP",NULL));
    GtkWidget *entry=gtk_entry_new();
    gtk_editable_set_text(GTK_EDITABLE(entry),name);
    gtk_entry_set_activates_default(GTK_ENTRY(entry),TRUE);
    adw_alert_dialog_set_extra_child(d,entry);
    adw_alert_dialog_add_responses(d,"cancel","Cancel","ok","Compress",NULL);
    adw_alert_dialog_set_default_response(d,"ok");
    g_object_set_data_full(G_OBJECT(d),"items",g_ptr_array_ref(items),(GDestroyNotify)g_ptr_array_unref);
    g_signal_connect(d,"response",G_CALLBACK(zip_named),items);
    adw_dialog_present(ADW_DIALOG(d),GTK_WIDGET(window));
    gtk_widget_grab_focus(entry);
}
