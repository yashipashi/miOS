#import <Foundation/Foundation.h>
#import <sqlite3.h>
#include <string.h>
static void inspect(NSString *file) {
    sqlite3 *db=NULL;
    if (sqlite3_open_v2(file.fileSystemRepresentation,&db,SQLITE_OPEN_READONLY,NULL)!=SQLITE_OK){sqlite3_close(db);return;}
    const char *tables[]={"history_items","history_visits","tabs"};
    for (size_t i=0;i<3;i++){
        char sql[180]; snprintf(sql,sizeof(sql),"PRAGMA table_info(%s)",tables[i]);
        sqlite3_stmt *q=NULL;
        if(sqlite3_prepare_v2(db,sql,-1,&q,NULL)!=SQLITE_OK)continue;
        BOOL header=NO;
        while(sqlite3_step(q)==SQLITE_ROW) {
            if(!header){fprintf(stderr,"%s %s",file.lastPathComponent.UTF8String,tables[i]);header=YES;}
            fprintf(stderr," %s",sqlite3_column_text(q,1));
        }
        if(header)fputc('\n',stderr);
        sqlite3_finalize(q);
    }
    const char *lookups[]={
    "SELECT cast(strftime('%s','now') as integer)-cast(max(v.visit_time)+978307200 as integer) FROM history_items i JOIN history_visits v ON i.id=v.history_item WHERE i.url='https://example.com/' AND v.title='Example Domain' AND v.load_successful=1",
    "SELECT count(*) FROM tabs WHERE url LIKE 'https://example.com/?mapple-check=%' OR user_visible_url LIKE 'https://example.com/?mapple-check=%'",
    "SELECT count(*) FROM tabs WHERE url='https://example.com/' AND title='Example Domain'",
    "SELECT count(*) FROM history_items WHERE url LIKE 'https://example.com/?mapple-check=%'",
    "SELECT count(*) FROM history_items i JOIN history_visits v ON i.id=v.history_item WHERE i.url='https://example.com/' AND v.title='Example Domain' AND v.load_successful=1",
    "SELECT count(*) FROM history_items i JOIN history_visits v ON i.id=v.history_item WHERE i.url LIKE 'https://example.com/?mapple-check=%' AND v.title='Example Domain' AND v.load_successful=1",
    "SELECT count(*) FROM tabs WHERE (url LIKE 'https://example.com/?mapple-check=%' OR last_viewed_url LIKE 'https://example.com/?mapple-check=%') AND title='Example Domain'",
    "SELECT count(*) FROM tabs WHERE url LIKE 'https://example.com/?mapple-check=%' AND title='Example Domain'"};
    for(size_t i=0;i<sizeof(lookups)/sizeof(*lookups);i++){
        sqlite3_stmt *q=NULL;
        if(sqlite3_prepare_v2(db,lookups[i],-1,&q,NULL)==SQLITE_OK && sqlite3_step(q)==SQLITE_ROW)
            fprintf(stderr,"validated test navigations in %s query %zu: %d\n",file.lastPathComponent.UTF8String,i,sqlite3_column_int(q,0));
        sqlite3_finalize(q);
    }
    sqlite3_close(db);
}
int main(void) {@autoreleasepool {
    for(NSString *name in @[@"History.db",@"BrowserState.db",@"SafariTabs.db"]) inspect([@"/private/var/mobile/Library/Safari" stringByAppendingPathComponent:name]);
    return 0;
}}
