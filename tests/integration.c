/* Only create and operate on this run's disposable fixtures. */
#define main files_entry
#include "../src/files.c"
#undef main

static void check_task(GTaskThreadFunc fn,gpointer data) {
    g_autoptr(GTask) task=g_task_new(NULL,cancel_job,NULL,NULL);
    g_task_set_task_data(task,data,NULL);
    g_task_run_in_thread_sync(task,fn);
    g_autoptr(GError) e=NULL;
    g_task_propagate_boolean(task,&e);
    g_assert_no_error(e);
}
int main(void) {
    cancel_job=g_cancellable_new();
    g_autoptr(GError) e=NULL;
    g_autofree char *path=g_dir_make_tmp("files-integration-XXXXXX",&e);
    g_assert_no_error(e);
    g_autoptr(GFile) root=g_file_new_for_path(path),src=g_file_get_child(root,"a file.txt"),
        zip=g_file_get_child(root,"test.zip"),out=g_file_get_child(root,"unpacked"),
        unpacked=g_file_get_child(out,"a file.txt");
    g_assert_true(g_file_set_contents(g_file_peek_path(src),"test data",-1,&e));
    g_autoptr(GPtrArray) items=file_array();
    g_autoptr(GFileInfo) info=g_file_query_info(src,"standard::name",0,NULL,&e);
    g_file_info_set_attribute_object(info,"standard::file",G_OBJECT(src));
    g_ptr_array_add(items,g_object_ref(info));
    Archive a={.dir=root,.out=zip,.items=items};
    check_task(archive_worker,&a);
    a.extract=TRUE;a.out=out;
    g_file_info_set_attribute_object(info,"standard::file",G_OBJECT(zip));
    check_task(archive_worker,&a);
    g_autofree char *s=NULL;
    g_assert_true(g_file_get_contents(g_file_peek_path(unpacked),&s,NULL,&e));
    g_assert_cmpstr(s,==,"test data");
    g_print("ZIP round trip passed\n");

    Batch b={.files=file_array(),.op="trash",.trashed=file_array(),.retry=file_array(),.policy=SKIP};
    g_ptr_array_add(b.files,g_object_ref(src));
    check_task(work,&b);
    if(b.failed)g_error("%s",b.first_error);
    g_assert_false(g_file_query_exists(src,NULL));
    b.op="undo";b.succeeded=0;
    for(int j=0;j<15 && !g_file_query_exists(src,NULL);j++) {
        g_usleep(200000);
        g_ptr_array_set_size(b.files,0);
        g_ptr_array_add(b.files,g_object_ref(src));
        check_task(work,&b);
        if(b.failed)g_error("%s",b.first_error);
    }
    g_assert_true(g_file_query_exists(src,NULL));
    g_assert_cmpuint(b.succeeded,==,1);
    g_print("Trash and recovery passed\n");
    g_ptr_array_unref(b.files);g_ptr_array_unref(b.trashed);g_ptr_array_unref(b.retry);
    g_assert_true(remove_tree(root,NULL,&e));
    g_clear_object(&cancel_job);
}
