struct LiveWindow {
    GtkWidget *window,*picture,*control,*macros,*popup,*scale,*enhance=nullptr;
    AnyViewer viewer;
    guint timer=0;
    int enhanceStep=0;                 // index into enhanceSteps[] (legacy video enhancement)
    string last,target,lastTitle;
    bool native=false,fullscreen=false,chooser=false;
    int mask=0,mx=0,my=0;
    std::shared_ptr<Picture> image;
    Viewport area(){
        return image?Viewport::fit(gtk_widget_get_width(picture),gtk_widget_get_height(picture),
            image->width,image->height,native):Viewport{};
    }
    void capture(bool on){
        if(!on){mask=0;gtk_widget_set_visible(popup,FALSE);}
        viewer.input().capture(on&&viewer.live());
        if(on)gtk_widget_grab_focus(picture);
    }
    void full(){
        if(fullscreen)gtk_window_unfullscreen(GTK_WINDOW(window));
        else gtk_window_fullscreen(GTK_WINDOW(window));
        fullscreen=!fullscreen;
    }
    void mouse(double x,double y,int wheel=0){
        mx=int(x);my=int(y);viewer.input().pointer(area(),mx,my,mask,wheel);
    }
    void iso(){
        capture(false);
        auto picker=gtk_file_chooser_native_new("Choose ISO for read-only sharing",GTK_WINDOW(window),
            GTK_FILE_CHOOSER_ACTION_OPEN,"Select","Cancel");
        auto filter=gtk_file_filter_new();
        gtk_file_filter_add_pattern(filter,"*.iso");gtk_file_filter_add_pattern(filter,"*.ISO");
        gtk_file_chooser_add_filter(GTK_FILE_CHOOSER(picker),filter);
        gtk_native_dialog_set_modal(GTK_NATIVE_DIALOG(picker),TRUE);
        chooser=true;
        g_signal_connect(picker,"response",G_CALLBACK(+[](GtkNativeDialog* d,int id,gpointer data){
            auto v=static_cast<LiveWindow*>(data);
            v->chooser=false;
            if(id==GTK_RESPONSE_ACCEPT){
                auto file=gtk_file_chooser_get_file(GTK_FILE_CHOOSER(d));
                auto path=file?g_file_get_path(file):nullptr;
                if(path){
                    auto confirm=gtk_message_dialog_new(GTK_WINDOW(v->window),GTK_DIALOG_MODAL,GTK_MESSAGE_WARNING,
                        GTK_BUTTONS_YES_NO,"Share %s read-only with %s? This experimental media connection may be unencrypted.",path,v->target.c_str());
                    gtk_dialog_set_default_response(GTK_DIALOG(confirm),GTK_RESPONSE_NO);
                    g_object_set_data_full(G_OBJECT(confirm),"iso",path,g_free);
                    v->chooser=true;
                    g_signal_connect(confirm,"response",G_CALLBACK(+[](GtkDialog* prompt,int answer,gpointer p){
                        auto self=static_cast<LiveWindow*>(p);
                        if(answer==GTK_RESPONSE_YES)
                            self->viewer.mount(static_cast<char*>(g_object_get_data(G_OBJECT(prompt),"iso")));
                        self->chooser=false;
                        gtk_window_destroy(GTK_WINDOW(prompt));
                    }),v);
                    gtk_window_present(GTK_WINDOW(confirm));
                }
                if(file)g_object_unref(file);
            }
            gtk_native_dialog_destroy(d);g_object_unref(d);
        }),this);
        gtk_native_dialog_show(GTK_NATIVE_DIALOG(picker));
    }
};
std::map<string,LiveWindow*> screens;
void wire(LiveWindow* v){
    gtk_widget_set_focusable(v->picture,TRUE);
    gtk_drawing_area_set_draw_func(GTK_DRAWING_AREA(v->picture),+[](GtkDrawingArea*,cairo_t* cr,int w,int h,gpointer data){
        auto self=static_cast<LiveWindow*>(data);
        cairo_set_source_rgb(cr,0,0,0);cairo_paint(cr);
        auto f=self->image;
        if(!f)return;
        auto a=Viewport::fit(w,h,f->width,f->height,self->native);
        if(!a.w||!a.h)return;
        auto surface=cairo_image_surface_create_for_data(reinterpret_cast<unsigned char*>(f->pixels.data()),
            CAIRO_FORMAT_RGB24,f->width,f->height,f->width*4);
        cairo_save(cr);cairo_translate(cr,a.x,a.y);
        cairo_scale(cr,double(a.w)/f->width,double(a.h)/f->height);
        cairo_set_source_surface(cr,surface,0,0);
        // 1:1 (native): no interpolation, exact pixels. Scaled (fit): smooth.
        cairo_pattern_set_filter(cairo_get_source(cr),self->native?CAIRO_FILTER_NEAREST:CAIRO_FILTER_BILINEAR);
        cairo_paint(cr);cairo_restore(cr);cairo_surface_destroy(surface);
    },v,nullptr);
    auto keys=gtk_event_controller_key_new();
    gtk_event_controller_set_propagation_phase(keys,GTK_PHASE_CAPTURE);
    g_signal_connect(keys,"key-pressed",G_CALLBACK(+[](GtkEventControllerKey*,guint k,guint code,GdkModifierType,gpointer data)->gboolean{
        auto self=static_cast<LiveWindow*>(data);
        if(gtk_widget_get_visible(self->popup)){
            if(k==GDK_KEY_Escape){gtk_widget_set_visible(self->popup,FALSE);return TRUE;}
            if(k!=GDK_KEY_F12)return FALSE;
        }
        if(k==GDK_KEY_F11||k==GDK_KEY_F12)return TRUE;
        if(!self->viewer.input().capturing())return FALSE;
        if(code>=8)self->viewer.input().key(usage(code-8),true);
        return TRUE;
    }),v);
    g_signal_connect(keys,"key-released",G_CALLBACK(+[](GtkEventControllerKey*,guint k,guint code,GdkModifierType,gpointer data){
        auto self=static_cast<LiveWindow*>(data);
        if(gtk_widget_get_visible(self->popup)&&k==GDK_KEY_F11)return;
        if(k==GDK_KEY_F11)self->full();
        else if(k==GDK_KEY_F12)self->capture(!self->viewer.input().capturing());
        else if(code>=8)self->viewer.input().key(usage(code-8),false);
    }),v);
    gtk_widget_add_controller(v->window,keys);
    g_signal_connect(v->window,"notify::is-active",G_CALLBACK(+[](GtkWindow* w,GParamSpec*,gpointer data){
        if(!gtk_window_is_active(w))static_cast<LiveWindow*>(data)->capture(false);
    }),v);
    auto motion=gtk_event_controller_motion_new();
    g_signal_connect(motion,"motion",G_CALLBACK(+[](GtkEventControllerMotion*,double x,double y,gpointer data){
        static_cast<LiveWindow*>(data)->mouse(x,y);
    }),v);
    gtk_widget_add_controller(v->picture,motion);
    auto click=gtk_gesture_click_new();
    gtk_gesture_single_set_button(GTK_GESTURE_SINGLE(click),0);
    g_signal_connect(click,"pressed",G_CALLBACK(+[](GtkGestureClick* gesture,int,double x,double y,gpointer data){
        auto self=static_cast<LiveWindow*>(data);
        if(gtk_widget_get_visible(self->popup)){
            gtk_widget_set_visible(self->popup,FALSE);
            gtk_widget_grab_focus(self->picture);return;
        }
        if(!self->viewer.input().capturing())return;
        auto btn=gtk_gesture_single_get_current_button(GTK_GESTURE_SINGLE(gesture));
        int a=x;int b=y;if(!self->area().map(a,b))return;
        self->mask|=btn==1?1:btn==2?4:btn==3?2:0;
        self->mouse(x,y);
    }),v);
    g_signal_connect(click,"released",G_CALLBACK(+[](GtkGestureClick* gesture,int,double x,double y,gpointer data){
        auto self=static_cast<LiveWindow*>(data);
        auto btn=gtk_gesture_single_get_current_button(GTK_GESTURE_SINGLE(gesture));
        self->mask&=~(btn==1?1:btn==2?4:btn==3?2:0);self->mouse(x,y);
    }),v);
    gtk_widget_add_controller(v->picture,GTK_EVENT_CONTROLLER(click));
    auto scroll=gtk_event_controller_scroll_new(GTK_EVENT_CONTROLLER_SCROLL_VERTICAL);
    g_signal_connect(scroll,"scroll",G_CALLBACK(+[](GtkEventControllerScroll*,double,double dy,gpointer data)->gboolean{
        auto self=static_cast<LiveWindow*>(data);
        if(dy)self->mouse(self->mx,self->my,dy>0?-1:1);
        return TRUE;
    }),v);
    gtk_widget_add_controller(v->picture,scroll);
}
void open_window(string target,string key,std::shared_ptr<Ticket> t){
        auto v=new LiveWindow;
        v->window=gtk_window_new();v->target=target;screens[target]=v;
        auto w=GTK_WINDOW(v->window);
        gtk_window_set_title(w,("Avobuck  /  "+host+"  /  "+target).c_str());
        gtk_window_set_default_size(w,1024,810);
        gtk_window_set_decorated(w,FALSE);   // borderless: the viewer strip carries min/max/close
        auto root=box(nullptr,false,0);
        gtk_window_set_child(w,root);
        // Wrap the toolbar in a window handle so dragging empty strip area moves the (undecorated) window.
        auto handle=add(root,gtk_window_handle_new());
        auto strip=box(nullptr,true,4,"viewerbar");
        gtk_window_handle_set_child(GTK_WINDOW_HANDLE(handle),strip);
        auto overlay=add(root,gtk_overlay_new());
        gtk_widget_set_vexpand(overlay,TRUE);
        auto choices=v->popup=add(nullptr,gtk_grid_new(),"macro-list");
        gtk_grid_set_row_spacing(GTK_GRID(choices),2);
        gtk_grid_set_column_spacing(GTK_GRID(choices),4);
        gtk_widget_set_halign(choices,GTK_ALIGN_START);
        gtk_widget_set_valign(choices,GTK_ALIGN_START);
        gtk_widget_set_visible(choices,FALSE);
        v->macros=button(strip,"Keyboard macros  ▾",[v]{
            bool open=!gtk_widget_get_visible(v->popup);
            gtk_widget_set_visible(v->popup,open);
            gtk_widget_grab_focus(open?gtk_widget_get_first_child(v->popup):v->picture);
        });
        gtk_widget_set_sensitive(v->macros,FALSE);
        int regularRow=0,ttyRow=0;
        for(size_t i=0;i<std::size(keyMacros);++i){
            auto choice=button(nullptr,keyMacros[i].label,[v,i]{
                gtk_widget_set_visible(v->popup,FALSE);
                gtk_widget_grab_focus(v->picture);
                v->viewer.input().chord(i);
            });
            bool tty=string(keyMacros[i].label).find("Ctrl+Alt+F")==0;
            gtk_grid_attach(GTK_GRID(choices),choice,tty?1:0,tty?ttyRow++:regularRow++,1,1);
        }
        fill(box(strip));
        v->control=button(strip,"Take Control (F12)",[v]{v->capture(!v->viewer.input().capturing());},"take");
        gtk_widget_set_size_request(v->control,164,-1);
        gtk_widget_set_sensitive(v->control,FALSE);
        button(strip,"Disconnect",[w]{gtk_window_close(w);},"disconnect");
        v->scale=button(strip,"1:1",[v]{
            v->native=!v->native;
            gtk_button_set_label(GTK_BUTTON(v->scale),v->native?"Fit":"1:1");
            gtk_widget_queue_draw(v->picture);
        });
        {   // weak analog ADC (both families): stack/average captures, toggle to compare
            v->enhance=button(strip,enhanceSteps[0].label,[v]{
                v->enhanceStep=(v->enhanceStep+1)%enhanceStepCount;
                auto& s=enhanceSteps[v->enhanceStep];
                v->viewer.set_enhance(s.depth,s.mode,s.sharpen);
                gtk_button_set_label(GTK_BUTTON(v->enhance),s.label);
            },"enhance");
            gtk_widget_set_tooltip_text(v->enhance,
                "Combine repeated captures to strengthen thin analog video. "
                "Stack adds frames (gain); Avg denoises. Toggle to compare the same screen.");
        }
        auto icon=[&](const char* name,const char* tip,Fn action){
            auto b=button(strip,"",action);
            gtk_button_set_icon_name(GTK_BUTTON(b),name);
            gtk_widget_set_tooltip_text(b,tip);
            return b;
        };
        icon("window-minimize-symbolic","Minimize",[w]{gtk_window_minimize(w);});
        auto maximize=icon("window-maximize-symbolic","Maximize or restore",[v,w]{
            if(v->fullscreen)v->full();
            if(gtk_window_is_maximized(w))gtk_window_unmaximize(w);
            else gtk_window_maximize(w);
        });
        auto full=icon("view-fullscreen-symbolic","Full screen (F11)",[v]{v->full();});
        g_signal_connect(w,"notify::maximized",G_CALLBACK(+[](GtkWindow* win,GParamSpec*,gpointer b){
            gtk_button_set_icon_name(GTK_BUTTON(b),gtk_window_is_maximized(win)?"window-restore-symbolic":"window-maximize-symbolic");
        }),maximize);
        g_signal_connect(w,"notify::fullscreened",G_CALLBACK(+[](GtkWindow* win,GParamSpec*,gpointer b){
            gtk_button_set_icon_name(GTK_BUTTON(b),gtk_window_is_fullscreen(win)?"view-restore-symbolic":"view-fullscreen-symbolic");
        }),full);
        v->picture=gtk_drawing_area_new();
        gtk_overlay_set_child(GTK_OVERLAY(overlay),v->picture);
        gtk_overlay_add_overlay(GTK_OVERLAY(overlay),choices);
        gtk_widget_set_vexpand(v->picture,TRUE);

        wire(v);
        if(family==Family::Legacy)
            v->viewer.start_legacy(host,legacy_config(host,key,legacyUser,legacyPass,legacyPort,legacyCascade,accumulate));
        else
            v->viewer.start_web(host,key,*t);
        v->timer=g_timeout_add(33,+[](gpointer data)->gboolean{
            auto self=static_cast<LiveWindow*>(data);
            string state;
            auto image=self->viewer.take(state);
            bool live=self->viewer.live(),control=self->viewer.input().capturing();
            gtk_widget_set_sensitive(self->control,live);
            gtk_widget_set_sensitive(self->macros,live&&control);
            if(!live||!control)gtk_widget_set_visible(self->popup,FALSE);
            if(self->last!=state){
                static const std::regex frameNumber("  /  Frame [0-9]+");
                auto title=std::regex_replace(state,frameNumber,"");
                self->last=state;
                if(title!=self->lastTitle){
                    self->lastTitle=title;
                    gtk_window_set_title(GTK_WINDOW(self->window),(self->target+"  /  "+title).c_str());
                }
                if(control)gtk_widget_add_css_class(self->control,"release");
                else gtk_widget_remove_css_class(self->control,"release");
                gtk_button_set_label(GTK_BUTTON(self->control),control?"Release (F12)":"Take Control (F12)");
            }
            if(image||(!live&&self->image)){
                self->image=live?image:nullptr;
                gtk_widget_queue_draw(self->picture);
            }
            return G_SOURCE_CONTINUE;
        },v);
        g_signal_connect(w,"close-request",G_CALLBACK(+[](GtkWindow* w,gpointer data)->gboolean{
            auto self=static_cast<LiveWindow*>(data);
            if(self->chooser)return TRUE;
            if(self->viewer.media_active()){
                self->viewer.media_detach();
                gtk_window_set_title(w,"Ejecting media. Close again when released.");
                return TRUE;
            }
            g_source_remove(self->timer);
            screens.erase(self->target);
            gtk_window_destroy(w);delete self;
            console_closed();
            return TRUE;
        }),v);
        gtk_window_present(w);
        console_closed();   // refresh the active page (session status just changed)
        message("Console opened. Choose another idle server to open a second window.");
}
void launch_view(string target,string key){
    if(screens.count(target)){gtk_window_present(GTK_WINDOW(screens.at(target)->window));return;}
    if(family==Family::Legacy){open_window(target,key,nullptr);return;}  // AVSP: no web ticket
    auto t=std::make_shared<Ticket>();
    run("Checking target and requesting a fresh session…",[=]{*t=open_target(*session,target);},
        [t,target,key]{open_window(target,key,t);});
}
