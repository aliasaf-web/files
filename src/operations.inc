/* Transfers run on one worker. All GTK access stays on the main thread. */
typedef struct {
    GPtrArray *files, *retry, *trashed;
    GFile *dest;
    const char *op;
    guint succeeded, failed, skipped;
    char *first_error;
    int policy;
    GdkContentProvider *clip;
} Batch;
static GdkContentProvider *cut_provider;
static GPtrArray *undo_files;
static GCancellable *cancel_job;
static GtkWidget *progress_row, *progress, *undo_button;
static int completed_items, total_items, fraction;
static guint tick_id;
static GPtrArray *file_array(void) {return g_ptr_array_new_with_free_func(g_object_unref);}
static void clear_cut(void) {
    GdkClipboard *cb=gtk_widget_get_clipboard(GTK_WIDGET(window));
    if(cut_provider && cut_provider==gdk_clipboard_get_content(cb))
        gdk_clipboard_set_content(cb,NULL);
    g_clear_object(&cut_provider);
    g_clear_pointer(&cut_files,g_ptr_array_unref);
    dim_cut();
}
static void remember_cut(GdkContentProvider *p,GPtrArray *files) {
    g_set_object(&cut_provider,p);
    g_clear_pointer(&cut_files,g_ptr_array_unref);
    cut_files=g_ptr_array_ref(files);
    dim_cut();
}
static void batch_free(gpointer p) {
    Batch *b=p;
    g_ptr_array_unref(b->files);
    g_ptr_array_unref(b->retry);
    g_ptr_array_unref(b->trashed);
    g_clear_object(&b->clip);
    g_object_unref(b->dest);
    g_free(b->first_error);
    g_free(b);
}
enum { STOP, SKIP, BOTH, REPLACE, CREATE };
typedef struct {
    GMutex lock;
    GCond ready;
    gboolean answered, all, missing, replaceable;
    int answer;
    char *path;
    GtkWidget *check;
} Question;
static void answered(AdwAlertDialog *d,const char *r,Question *q) {
    g_mutex_lock(&q->lock);
    q->answer=!strcmp(r,"both")?BOTH:!strcmp(r,"replace")?REPLACE:
              !strcmp(r,"skip")?SKIP:!strcmp(r,"create")?CREATE:STOP;
    q->all=gtk_check_button_get_active(GTK_CHECK_BUTTON(q->check));
    q->answered=TRUE;
    g_cond_signal(&q->ready);
    g_mutex_unlock(&q->lock);
}
static gboolean ask_user(gpointer p) {
    Question *q=p;
    AdwAlertDialog *d=ADW_ALERT_DIALOG(adw_alert_dialog_new(
        q->missing?"Recreate missing folder?":"Name already in use",q->path));
    q->check=gtk_check_button_new_with_label("Apply to remaining conflicts");
    if(!q->missing) adw_alert_dialog_set_extra_child(d,q->check);
    else {g_object_ref_sink(q->check);g_object_set_data_full(G_OBJECT(d),"check",q->check,g_object_unref);}
    adw_alert_dialog_add_responses(d,"cancel","Cancel","skip","Skip",NULL);
    adw_alert_dialog_set_close_response(d,"cancel");
    adw_alert_dialog_set_default_response(d,"cancel");
    if(q->missing) adw_alert_dialog_add_response(d,"create","Create Folder");
    else {
        adw_alert_dialog_add_response(d,"both","Keep Both");
        if(q->replaceable) {
            adw_alert_dialog_add_response(d,"replace","Replace");
            adw_alert_dialog_set_response_appearance(d,"replace",ADW_RESPONSE_DESTRUCTIVE);
        }
    }
    g_signal_connect(d,"response",G_CALLBACK(answered),q);
    adw_dialog_present(ADW_DIALOG(d),GTK_WIDGET(window));
    return G_SOURCE_REMOVE;
}
static int decide(Batch *b,GFile *path,gboolean missing,gboolean replaceable) {
    if(!missing && b->policy && (b->policy!=REPLACE || replaceable)) return b->policy;
    Question q={.path=g_file_get_parse_name(path),.missing=missing,.replaceable=replaceable};
    g_mutex_init(&q.lock); g_cond_init(&q.ready);
    g_mutex_lock(&q.lock);
    g_idle_add(ask_user,&q);
    while(!q.answered) g_cond_wait(&q.ready,&q.lock);
    g_mutex_unlock(&q.lock);
    g_mutex_clear(&q.lock);g_cond_clear(&q.ready);g_free(q.path);
    if(q.all && !missing) b->policy=q.answer;
    if(q.answer==STOP) g_cancellable_cancel(cancel_job);
    return q.answer;
}
static GFileType kind(GFile *f) {
    return g_file_query_file_type(f,G_FILE_QUERY_INFO_NOFOLLOW_SYMLINKS,NULL);
}
static void byte_progress(goffset n,goffset total,gpointer data) {
    if(total>0) g_atomic_int_set(&fraction,(int)(1000.0*n/total));
}
static gboolean remove_tree(GFile *f,GCancellable *c,GError **err) {
    if(g_cancellable_set_error_if_cancelled(c,err)) return FALSE;
    if(kind(f)==G_FILE_TYPE_DIRECTORY && !g_file_has_uri_scheme(f,"trash")) {
        if(g_file_is_native(f)) {
            g_autoptr(GFile) parent=g_file_get_parent(f);
            struct stat self,p;
            if(!parent || lstat(g_file_peek_path(f),&self) || stat(g_file_peek_path(parent),&p) || self.st_dev!=p.st_dev) {
                g_set_error_literal(err,G_IO_ERROR,G_IO_ERROR_FAILED,"Cannot remove a mounted or unavailable folder.");
                return FALSE;
            }
        }
        g_autoptr(GFileEnumerator) en=g_file_enumerate_children(f,"standard::name",G_FILE_QUERY_INFO_NOFOLLOW_SYMLINKS,c,err);
        if(!en) return FALSE;
        for(;;) {
            g_autoptr(GFileInfo) i=g_file_enumerator_next_file(en,c,err);
            if(!i) {if(*err) return FALSE;break;}
            g_autoptr(GFile) child=g_file_enumerator_get_child(en,i);
            if(!remove_tree(child,c,err)) return FALSE;
        }
    }
    return g_file_delete(f,c,err);
}
static gboolean copy_tree(GFile *src,GFile *dst,GCancellable *c,GError **err) {
    if(g_cancellable_set_error_if_cancelled(c,err)) return FALSE;
    if(kind(src)!=G_FILE_TYPE_DIRECTORY)
        return g_file_copy(src,dst,G_FILE_COPY_NOFOLLOW_SYMLINKS,c,byte_progress,NULL,err);
    if(!g_file_make_directory(dst,c,err)) return FALSE;
    g_autoptr(GFileEnumerator) en=g_file_enumerate_children(src,"standard::name",G_FILE_QUERY_INFO_NOFOLLOW_SYMLINKS,c,err);
    if(!en) return FALSE;
    for(;;) {
        g_autoptr(GFileInfo) i=g_file_enumerator_next_file(en,c,err);
        if(!i) {
            if(*err) return FALSE;
            if(g_file_is_native(src) && g_file_is_native(dst)) {
                g_autoptr(GFileInfo) info=g_file_query_info(src,"unix::mode",G_FILE_QUERY_INFO_NOFOLLOW_SYMLINKS,c,err);
                if(!info) return FALSE;
                if(g_file_info_has_attribute(info,"unix::mode"))
                    return g_file_set_attribute_uint32(dst,"unix::mode",g_file_info_get_attribute_uint32(info,"unix::mode")&0777,G_FILE_QUERY_INFO_NOFOLLOW_SYMLINKS,c,err);
            }
            return TRUE;
        }
        g_autoptr(GFile) child=g_file_enumerator_get_child(en,i);
        g_autoptr(GFile) out=g_file_get_child(dst,g_file_info_get_name(i));
        if(!copy_tree(child,out,c,err)) return FALSE;
    }
}
static GFile *duplicate_name(GFile *dest,const char *name,gboolean folder) {
    const char *dot=folder?NULL:strrchr(name,'.');
    if(!dot || dot==name) dot=name+strlen(name);
    for(int j=1;j<10000;j++) {
        g_autofree char *suffix=j==1?g_strdup("copy"):g_strdup_printf("copy %d",j);
        g_autofree char *s=g_strdup_printf("%.*s (%s)%s",(int)(dot-name),name,suffix,dot);
        GFile *f=g_file_get_child(dest,s);
        if(kind(f)==G_FILE_TYPE_UNKNOWN) return f;
        g_object_unref(f);
    }
    return NULL;
}
static gboolean staged(GFile *src,GFile *dest,GFile *dst,gboolean move,gboolean replace,GError **err) {
    GFileCopyFlags flags=G_FILE_COPY_NOFOLLOW_SYMLINKS|(replace?G_FILE_COPY_OVERWRITE:0);
    if(move) {
        if(g_file_move(src,dst,flags|G_FILE_COPY_NO_FALLBACK_FOR_MOVE,cancel_job,NULL,NULL,err)) return TRUE;
        if(!g_error_matches(*err,G_IO_ERROR,G_IO_ERROR_NOT_SUPPORTED) &&
           !g_error_matches(*err,G_IO_ERROR,G_IO_ERROR_WOULD_RECURSE)) return FALSE;
        g_clear_error(err);
        if(g_file_has_uri_scheme(src,"trash"))
            return g_file_move(src,dst,flags,cancel_job,byte_progress,NULL,err);
    }
    g_autofree char *id=g_uuid_string_random();
    g_autofree char *tmp=g_strconcat(".files-",id,NULL);
    g_autoptr(GFile) stage=g_file_get_child(dest,tmp);
    if(!g_file_make_directory(stage,cancel_job,err)) return FALSE;
    g_autoptr(GFile) item=g_file_get_child(stage,"data");
    gboolean ok=copy_tree(src,item,cancel_job,err) &&
        g_file_move(item,dst,flags|G_FILE_COPY_NO_FALLBACK_FOR_MOVE,cancel_job,NULL,NULL,err);
    g_autoptr(GError) cleanup=NULL;
    remove_tree(stage,NULL,&cleanup);
    if(ok && move && !g_file_trash(src,cancel_job,err)) {
        g_prefix_error(err,"Copied, but the original could not be moved to Trash. ");
        return FALSE;
    }
    return ok;
}
static gboolean transfer_item(Batch *b,GFile *src,GFile *dest,const char *name,gboolean move,GError **err) {
    if(!name || !strcmp(name,"/") || g_file_has_prefix(dest,src) || g_file_equal(src,dest)) goto invalid;
    if(g_file_is_native(src)&&g_file_is_native(dest)&&kind(src)==G_FILE_TYPE_DIRECTORY) {
        g_autofree char *a=realpath(g_file_peek_path(src),NULL),*d=realpath(g_file_peek_path(dest),NULL);
        if(a && d) {
            g_autoptr(GFile) from=g_file_new_for_path(a),to=g_file_new_for_path(d);
            if(g_file_equal(from,to)||g_file_has_prefix(to,from)) goto invalid;
        }
    }
    {
        g_autoptr(GFile) dst=g_file_get_child(dest,name);
        gboolean same=g_file_equal(src,dst),replace=FALSE;
        if(same && move) return TRUE;
        GFileType type=kind(dst);
        if(same || type!=G_FILE_TYPE_UNKNOWN) {
            gboolean regular=type==G_FILE_TYPE_REGULAR && kind(src)==G_FILE_TYPE_REGULAR;
            int choice=same?BOTH:decide(b,dst,FALSE,regular);
            if(choice==BOTH) {
                g_clear_object(&dst);
                dst=duplicate_name(dest,name,kind(src)==G_FILE_TYPE_DIRECTORY);
                if(!dst) {g_set_error_literal(err,G_IO_ERROR,G_IO_ERROR_EXISTS,"No available name.");return FALSE;}
            } else if(choice==REPLACE) replace=TRUE;
            else return FALSE;
        }
        return staged(src,dest,dst,move,replace,err);
    }
invalid:
    g_set_error_literal(err,G_IO_ERROR,G_IO_ERROR_FAILED,"Choose a destination outside the source folder.");
    return FALSE;
}
static gboolean restore_file(Batch *b,GFile *src,GError **e) {
    g_autoptr(GFileInfo) i=g_file_query_info(src,"trash::orig-path",0,cancel_job,e);
    if(!i) return FALSE;
    const char *path=g_file_info_get_attribute_byte_string(i,"trash::orig-path");
    if(!path) {g_set_error_literal(e,G_IO_ERROR,G_IO_ERROR_FAILED,"Select a top-level Trash item.");return FALSE;}
    g_autoptr(GFile) out=g_file_new_for_path(path),parent=g_file_get_parent(out);
    g_autofree char *name=g_file_get_basename(out);
    if(!parent) return FALSE;
    if(!g_file_query_exists(parent,cancel_job)) {
        if(decide(b,parent,TRUE,FALSE)!=CREATE) return FALSE;
        if(!g_file_make_directory_with_parents(parent,cancel_job,e)) return FALSE;
    }
    return transfer_item(b,src,parent,name,TRUE,e);
}
static void work(GTask *task,gpointer source,gpointer data,GCancellable *cancel) {
    Batch *b=data;
    GError *e=NULL;
    gboolean empty=!strcmp(b->op,"empty"),undo=!strcmp(b->op,"undo");
    if(empty || undo) {
        g_autoptr(GFile) root=g_file_new_for_uri("trash:///");
        g_autoptr(GFileEnumerator) en=g_file_enumerate_children(root,"standard::name,trash::orig-path",
            G_FILE_QUERY_INFO_NOFOLLOW_SYMLINKS,cancel,&e);
        g_autoptr(GPtrArray) matches=file_array();
        g_autoptr(GHashTable) lookup=g_hash_table_new_full(g_str_hash,g_str_equal,g_free,g_object_unref);
        g_autoptr(GHashTable) ambiguous=g_hash_table_new_full(g_str_hash,g_str_equal,g_free,NULL);
        while(en) {
            g_autoptr(GFileInfo) i=g_file_enumerator_next_file(en,cancel,&e);
            if(!i) break;
            const char *path=g_file_info_get_attribute_byte_string(i,"trash::orig-path");
            if(empty) g_ptr_array_add(matches,g_file_enumerator_get_child(en,i));
            else if(path) {
                if(g_hash_table_contains(lookup,path)) g_hash_table_add(ambiguous,g_strdup(path));
                g_hash_table_replace(lookup,g_strdup(path),g_file_enumerator_get_child(en,i));
            }
        }
        if(e) {g_task_return_error(task,e);return;}
        if(undo) for(guint j=0;j<b->files->len;j++) {
            const char *s=g_file_peek_path(b->files->pdata[j]);
            GFile *f=s?g_hash_table_lookup(lookup,s):NULL;
            if(f && !g_hash_table_contains(ambiguous,s)) g_ptr_array_add(matches,g_object_ref(f));
            else b->skipped++;
        }
        g_ptr_array_unref(b->files);
        b->files=g_ptr_array_ref(matches);
    }
    g_atomic_int_set(&total_items,b->files->len);
    for(guint j=0;j<b->files->len;j++) {
        GFile *f=b->files->pdata[j];
        gboolean ok=FALSE;
        if(!g_cancellable_is_cancelled(cancel)) {
            if(empty || !strcmp(b->op,"delete")) ok=remove_tree(f,cancel,&e);
            else if(!strcmp(b->op,"trash")) {
                ok=g_file_trash(f,cancel,&e);
                if(ok) g_ptr_array_add(b->trashed,g_object_ref(f));
            } else if(undo || !strcmp(b->op,"restore")) ok=restore_file(b,f,&e);
            else {
                g_autofree char *name=g_file_get_basename(f);
                ok=transfer_item(b,f,b->dest,name,!strcmp(b->op,"move"),&e);
            }
        }
        if(ok) b->succeeded++;
        else {
            g_ptr_array_add(b->retry,g_object_ref(f));
            if(e && !g_error_matches(e,G_IO_ERROR,G_IO_ERROR_CANCELLED)) {
                b->failed++;
                if(!b->first_error) {
                    g_autofree char *s=g_file_get_parse_name(f);
                    b->first_error=g_strdup_printf("%s\n%s",s,e->message);
                }
            } else b->skipped++;
        }
        g_clear_error(&e);
        g_atomic_int_set(&fraction,0);
        g_atomic_int_set(&completed_items,j+1);
    }
    g_task_return_boolean(task,TRUE);
}
static gboolean tick(gpointer p) {
    int n=g_atomic_int_get(&total_items),k=g_atomic_int_get(&completed_items);
    if(n) {
        double f=MIN(1.,(k+g_atomic_int_get(&fraction)/1000.)/n);
        gtk_progress_bar_set_fraction(GTK_PROGRESS_BAR(progress),f);
        g_autofree char *s=g_strdup_printf("%d of %d complete",k,n);
        gtk_progress_bar_set_text(GTK_PROGRESS_BAR(progress),s);
    } else {
        gtk_progress_bar_set_text(GTK_PROGRESS_BAR(progress),"Working…");
        gtk_progress_bar_pulse(GTK_PROGRESS_BAR(progress));
    }
    return G_SOURCE_CONTINUE;
}
static void busy(int delta) {
    jobs+=delta;
    gtk_widget_set_sensitive(empty_button,!jobs && g_list_model_get_n_items(G_LIST_MODEL(active()->dir))>0);
    gtk_widget_set_sensitive(undo_button,!jobs);
    gtk_widget_set_visible(progress_row,jobs>0);
    if(!jobs) {
        if(tick_id) g_source_remove(tick_id);
        tick_id=0;
        g_clear_object(&cancel_job);
    } else if(!tick_id) {
        cancel_job=g_cancellable_new();
        g_atomic_int_set(&completed_items,0);g_atomic_int_set(&total_items,0);g_atomic_int_set(&fraction,0);
        tick(NULL);tick_id=g_timeout_add(100,tick,NULL);
    }
    summary(active());
}
static void done(GObject *o,GAsyncResult *res,gpointer data) {
    GError *e=NULL;
    Batch *b=g_task_get_task_data(G_TASK(res));
    g_task_propagate_boolean(G_TASK(res),&e);
    gboolean cancelled=g_cancellable_is_cancelled(cancel_job);
    busy(-1);
    space(current(active()));
    if(b->clip && b->clip==cut_provider && b->clip==gdk_clipboard_get_content(gtk_widget_get_clipboard(GTK_WIDGET(window)))) {
        if(!b->retry->len) clear_cut();
        else {
            g_autoptr(GdkContentProvider) p=clipboard_files(b->retry,TRUE);
            gdk_clipboard_set_content(gtk_widget_get_clipboard(GTK_WIDGET(window)),p);
            remember_cut(p,b->retry);
        }
    }
    if(b->trashed->len || !strcmp(b->op,"empty") || !strcmp(b->op,"undo")) {
        g_clear_pointer(&undo_files,g_ptr_array_unref);
        if(b->trashed->len) undo_files=g_ptr_array_ref(b->trashed);
        gtk_widget_set_visible(undo_button,undo_files!=NULL);
    }
    if(e) report(e);
    else if(b->failed || b->skipped || cancelled) {
        g_autofree char *s=g_strdup_printf("%s%u completed · %u skipped · %u failed\n%s",
            cancelled?"Cancelled. ":"",b->succeeded,b->skipped,b->failed,
            b->first_error?b->first_error:!strcmp(b->op,"undo")?"Check Trash for missing or duplicate names.":"");
        error_msg(s);
    } else {
        g_autofree char *s=g_strdup_printf("%u %s %s",b->succeeded,b->succeeded==1?"item":"items",
            !strcmp(b->op,"trash")?"moved to Trash":!strcmp(b->op,"copy")?"copied":
            !strcmp(b->op,"move")?"moved":!strcmp(b->op,"restore")||!strcmp(b->op,"undo")?"restored":"deleted");
        notice(s);
    }
}
static void run_batch(const char *op,GPtrArray *files,GFile *dest) {
    if(jobs) {notice("Finish or cancel the current operation first.");return;}
    if((!strcmp(op,"copy") || !strcmp(op,"move")) && g_file_has_uri_scheme(dest,"trash")) {
        error_msg("Use Move to Trash instead.");return;
    }
    busy(1);
    Batch *b=g_new0(Batch,1);
    b->op=op;b->files=g_ptr_array_ref(files);b->dest=g_object_ref(dest);
    b->retry=file_array();b->trashed=file_array();
    if(!strcmp(op,"move") && cut_provider && files==cut_files) b->clip=g_object_ref(cut_provider);
    g_autoptr(GTask) task=g_task_new(NULL,cancel_job,done,NULL);
    g_task_set_check_cancellable(task,FALSE);
    g_task_set_task_data(task,b,batch_free);
    g_task_run_in_thread(task,work);
}
static void confirmed_delete(AdwAlertDialog *d,const char *response,GPtrArray *files) {
    if(!strcmp(response,"delete")) run_batch("delete",files,current(active()));
}
static void ask_delete(GPtrArray *files) {
    g_autofree char *path=files->len==1?g_file_get_parse_name(files->pdata[0]):g_strdup_printf("%u selected items",files->len);
    g_autofree char *msg=g_strdup_printf("%s\n\nThis includes all folder contents and cannot be undone.",path);
    AdwAlertDialog *d=ADW_ALERT_DIALOG(adw_alert_dialog_new("Permanently delete?",msg));
    adw_alert_dialog_add_responses(d,"cancel","Cancel","delete","Delete Permanently",NULL);
    adw_alert_dialog_set_close_response(d,"cancel");
    adw_alert_dialog_set_default_response(d,"cancel");
    adw_alert_dialog_set_response_appearance(d,"delete",ADW_RESPONSE_DESTRUCTIVE);
    g_object_set_data_full(G_OBJECT(d),"files",g_ptr_array_ref(files),(GDestroyNotify)g_ptr_array_unref);
    g_signal_connect(d,"response",G_CALLBACK(confirmed_delete),files);
    adw_dialog_present(ADW_DIALOG(d),GTK_WIDGET(window));
}
