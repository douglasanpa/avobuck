// Independent Win32 viewer windows share no drawing or input state.
enum { Capture=400, Scale, MinView, MaxView, Full, Macros, Mount, Eject, QuitView, Enhance };
struct Screen {
    AnyViewer viewer;
    std::shared_ptr<Picture> image;
    string target,last,title;
    int enhanceStep=0;                 // index into enhanceSteps[] (legacy video enhancement)
    bool native=false,full=false,controlShown=false;
    HWND toggle=nullptr;
    static constexpr int bar=36;
    void layout(HWND d,int width){
        int right=width-5;
        for(auto id:{Full,MaxView,MinView,Scale,QuitView,Capture,Enhance}){
            HWND b=GetDlgItem(d,id);
            if(!b)continue;                                   // Enhance exists on legacy only
            int w=id==QuitView?92:id==Capture?144:id==Enhance?120:id==Scale?48:32;
            MoveWindow(b,right-w,4,w,bar-8,TRUE);
            right-=w+4;
        }
    }
    RECT saved{};
    HDC buffer=nullptr;
    HBITMAP bitmap=nullptr;
    HGDIOBJ original=nullptr;
    int width=0,height=0;
    void clear(){
        if(buffer){SelectObject(buffer,original);DeleteObject(bitmap);DeleteDC(buffer);}
        buffer=nullptr;
    }
    ~Screen(){clear();}
    Viewport area(int w,int h)const{
        if(!image||h<=bar)return {};
        auto view=Viewport::fit(w,h-bar,image->width,image->height,native);
        view.y+=bar;
        return view;
    }
    void paint(HWND d){
        PAINTSTRUCT paint{};auto dc=BeginPaint(d,&paint);
        RECT r{};GetClientRect(d,&r);
        if(!r.right||!r.bottom){EndPaint(d,&paint);return;}
        if(!buffer||width!=r.right||height!=r.bottom){
            clear();width=r.right;height=r.bottom;
            buffer=CreateCompatibleDC(dc);bitmap=CreateCompatibleBitmap(dc,width,height);
            if(!buffer||!bitmap){
                if(buffer)DeleteDC(buffer);
                if(bitmap)DeleteObject(bitmap);
                buffer=nullptr;EndPaint(d,&paint);return;
            }
            original=SelectObject(buffer,bitmap);
        }
        FillRect(buffer,&r,(HBRUSH)GetStockObject(BLACK_BRUSH));
        RECT strip{0,0,width,bar};
        SetDCBrushColor(buffer,RGB(20,40,62));
        FillRect(buffer,&strip,(HBRUSH)GetStockObject(DC_BRUSH));
        r.top=bar;
        if(auto f=image){
            BITMAPINFO info{};auto& h=info.bmiHeader;
            h.biSize=sizeof(h);h.biWidth=f->width;h.biHeight=-int(f->height);h.biPlanes=1;
            h.biBitCount=32;h.biCompression=BI_RGB;
            auto v=area(width,height);
            // 1:1 (native): no interpolation, exact pixels. Scaled (fit): smooth.
            SetStretchBltMode(buffer,native?COLORONCOLOR:HALFTONE);SetBrushOrgEx(buffer,0,0,nullptr);
            StretchDIBits(buffer,v.x,v.y,v.w,v.h,0,0,f->width,f->height,
                f->pixels.data(),&info,DIB_RGB_COLORS,SRCCOPY);
        }else{
            SetTextColor(buffer,RGB(230,240,245));SetBkMode(buffer,TRANSPARENT);
            DrawTextW(buffer,wide(last).c_str(),-1,&r,DT_CENTER|DT_VCENTER|DT_SINGLELINE);
        }
        BitBlt(dc,0,0,width,height,buffer,0,0,SRCCOPY);
        EndPaint(d,&paint);
    }
};
std::map<string,HWND> screens;
LRESULT CALLBACK video_window(HWND d,UINT msg,WPARAM wp,LPARAM lp){
    auto s=reinterpret_cast<Screen*>(GetWindowLongPtrW(d,GWLP_USERDATA));
    if(msg==WM_CREATE){
        s=static_cast<Screen*>(reinterpret_cast<CREATESTRUCT*>(lp)->lpCreateParams);
        SetWindowLongPtrW(d,GWLP_USERDATA,(LONG_PTR)s);
        auto button=[&](int id,const wchar_t* label){
            return CreateWindowW(L"BUTTON",label,WS_CHILD|WS_VISIBLE|BS_OWNERDRAW,
                5,4,140,Screen::bar-8,d,(HMENU)(INT_PTR)id,instance,nullptr);
        };
        button(Macros,L"Keyboard macros  ▾");
        button(Scale,L"1:1");button(MinView,L"Minimize");button(MaxView,L"Maximize");
        button(Full,L"Full screen");
        s->toggle=button(Capture,L"Take Control (F12)");
        button(QuitView,L"Disconnect");
        button(Enhance,wide(enhanceSteps[0].label).c_str()); // weak-ADC video enhance (both families)
        EnableWindow(s->toggle,FALSE);EnableWindow(GetDlgItem(d,Macros),FALSE);
        SetTimer(d,1,33,nullptr);
        return 0;
    }
    if(!s)return DefWindowProcW(d,msg,wp,lp);
    auto& v=s->viewer;auto& input=v.input();
    auto release=[&]{input.capture(false);if(GetCapture()==d)ReleaseCapture();};
    if(msg==WM_DRAWITEM){
        auto item=reinterpret_cast<DRAWITEMSTRUCT*>(lp);
        auto dc=item->hDC;
        bool pressed=item->itemState&ODS_SELECTED;
        COLORREF fill=s->controlShown?(pressed?RGB(145,36,44):RGB(189,52,62))
                                      :(pressed?RGB(6,94,88):RGB(8,126,117));
        if(wp!=Capture)fill=pressed?RGB(30,53,76):wp==QuitView?RGB(144,46,58):RGB(50,75,99);
        if(wp==Enhance&&s->enhanceStep>0)fill=pressed?RGB(6,94,88):RGB(8,126,117);   // on = teal
        SetDCBrushColor(dc,item->itemState&ODS_DISABLED?RGB(74,91,108):fill);
        FillRect(dc,&item->rcItem,(HBRUSH)GetStockObject(DC_BRUSH));
        SelectObject(dc,GetStockObject(DEFAULT_GUI_FONT));
        SetTextColor(dc,RGB(255,255,255));SetBkMode(dc,TRANSPARENT);
        if(wp==MinView||wp==MaxView||wp==Full){
            int x=item->rcItem.right/2,y=item->rcItem.bottom/2;
            auto pen=SelectObject(dc,GetStockObject(WHITE_PEN));
            auto brush=SelectObject(dc,GetStockObject(HOLLOW_BRUSH));
            if(wp==MinView){MoveToEx(dc,x-6,y+4,nullptr);LineTo(dc,x+7,y+4);}
            if(wp==MaxView){
                if(IsZoomed(d))Rectangle(dc,x-3,y-6,x+7,y+4);
                Rectangle(dc,x-6,y-4,x+(IsZoomed(d)?4:7),y+6);
            }
            if(wp==Full)for(int a:{-1,1})for(int b:{-1,1}){
                int r=s->full?2:7,t=9-r;
                MoveToEx(dc,x+a*t,y+b*r,nullptr);LineTo(dc,x+a*r,y+b*r);LineTo(dc,x+a*r,y+b*t);
            }
            SelectObject(dc,brush);SelectObject(dc,pen);return TRUE;
        }
        wchar_t text[64]{};
        GetWindowTextW(item->hwndItem,text,64);
        DrawTextW(dc,text,-1,&item->rcItem,DT_CENTER|DT_VCENTER|DT_SINGLELINE);
        return TRUE;
    }
    if(msg==WM_ERASEBKGND)return 1;
    if(msg==WM_PAINT){s->paint(d);return 0;}
    if(msg==WM_TIMER){
        string state;
        if(auto image=v.take(state)){s->image=image;InvalidateRect(d,nullptr,FALSE);}
        if(state!=s->last){
            EnableWindow(s->toggle,v.live());
            bool control=input.capturing();
            if(s->controlShown!=control){
                s->controlShown=control;
                EnableWindow(GetDlgItem(d,Macros),control);
                SetWindowTextW(s->toggle,control?L"Release (F12)":L"Take Control (F12)");
                InvalidateRect(s->toggle,nullptr,TRUE);
            }
            s->last=state;
            // Keep the frame counter out of the non-client repaint path.
            static const std::regex frameNumber("  /  Frame [0-9]+");
            string title=std::regex_replace(state,frameNumber,"");
            if(title!=s->title){s->title=title;SetWindowTextW(d,wide(s->target+"  /  "+title).c_str());}
            if(!v.live()){release();s->image.reset();InvalidateRect(d,nullptr,FALSE);}
        }
        return 0;
    }
    if(msg==WM_GETMINMAXINFO){
        auto mmi=reinterpret_cast<MINMAXINFO*>(lp);
        mmi->ptMinTrackSize.x=590;
        // Borderless maximize must stop at the work area (not cover the taskbar); allow
        // the larger full-monitor size for our own fullscreen (SetWindowPos to rcMonitor).
        MONITORINFO mi{};mi.cbSize=sizeof(mi);
        if(GetMonitorInfoW(MonitorFromWindow(d,MONITOR_DEFAULTTONEAREST),&mi)){
            RECT wk=mi.rcWork,mo=mi.rcMonitor;
            mmi->ptMaxPosition.x=wk.left-mo.left;mmi->ptMaxPosition.y=wk.top-mo.top;
            mmi->ptMaxSize.x=wk.right-wk.left;mmi->ptMaxSize.y=wk.bottom-wk.top;
            mmi->ptMaxTrackSize.x=mo.right-mo.left;mmi->ptMaxTrackSize.y=mo.bottom-mo.top;
        }
        return 0;
    }
    if(msg==WM_SIZE){s->layout(d,LOWORD(lp));InvalidateRect(d,nullptr,FALSE);return 0;}
    if((msg==WM_KILLFOCUS&&!IsChild(d,(HWND)wp))||msg==WM_CANCELMODE||
       (msg==WM_ACTIVATE&&LOWORD(wp)==WA_INACTIVE))release();
    if(msg==WM_CAPTURECHANGED && input.capturing()){
        RECT r{};GetClientRect(d,&r);POINT pt{};GetCursorPos(&pt);ScreenToClient(d,&pt);
        input.pointer(s->area(r.right,r.bottom),pt.x,pt.y,0);
    }
    if(msg==WM_COMMAND){
        if(lp)SetFocus(d);
        switch(LOWORD(wp)){
            case Capture: if(v.live())input.capture(!input.capturing());break;
            case Macros:{
                if(!input.capturing())break;
                HMENU menu=CreatePopupMenu();
                int id=1;
                for(auto& macro:keyMacros)AppendMenuW(menu,MF_STRING,id++,wide(macro.label).c_str());
                RECT r{};GetWindowRect(GetDlgItem(d,Macros),&r);
                int chosen=TrackPopupMenu(menu,TPM_RETURNCMD|TPM_NONOTIFY,r.left,r.bottom,0,d,nullptr);
                DestroyMenu(menu);
                if(chosen)input.chord(chosen-1);
                break;
            }
            case Scale:
                s->native=!s->native;
                SetDlgItemTextW(d,Scale,s->native?L"Fit":L"1:1");
                InvalidateRect(d,nullptr,FALSE);break;
            case Enhance:{                               // cycle Off -> Stack -> Avg, live
                s->enhanceStep=(s->enhanceStep+1)%enhanceStepCount;
                auto& st=enhanceSteps[s->enhanceStep];
                v.set_enhance(st.depth,st.mode,st.sharpen);
                SetWindowTextW(GetDlgItem(d,Enhance),wide(st.label).c_str());
                InvalidateRect(GetDlgItem(d,Enhance),nullptr,TRUE);break;
            }
            case MinView: ShowWindow(d,SW_MINIMIZE);break;
            case MaxView:
                if(s->full)SendMessageW(d,WM_COMMAND,Full,0);
                ShowWindow(d,IsZoomed(d)?SW_RESTORE:SW_MAXIMIZE);break;
            case Full:{
                if(!s->full){
                    GetWindowRect(d,&s->saved);
                    MONITORINFO m{};m.cbSize=sizeof(m);GetMonitorInfoW(MonitorFromWindow(d,MONITOR_DEFAULTTONEAREST),&m);
                    auto r=m.rcMonitor;
                    SetWindowLongW(d,GWL_STYLE,WS_POPUP|WS_VISIBLE|WS_CLIPCHILDREN);
                    SetWindowPos(d,HWND_TOP,r.left,r.top,r.right-r.left,r.bottom-r.top,SWP_FRAMECHANGED);
                }else{
                    auto r=s->saved;SetWindowLongW(d,GWL_STYLE,WS_POPUP|WS_THICKFRAME|WS_SYSMENU|WS_MINIMIZEBOX|WS_MAXIMIZEBOX|WS_VISIBLE|WS_CLIPCHILDREN);
                    SetWindowPos(d,nullptr,r.left,r.top,r.right-r.left,r.bottom-r.top,SWP_FRAMECHANGED|SWP_NOZORDER);
                }
                s->full=!s->full;
                InvalidateRect(GetDlgItem(d,Full),nullptr,TRUE);break;
            }
            case Mount:{
                if(!v.can_mount()||v.media_active())break;
                release();
                wchar_t file[32768]{};
                OPENFILENAMEW f{};f.lStructSize=sizeof(f);f.hwndOwner=d;f.lpstrFile=file;
                f.nMaxFile=32768;f.lpstrFilter=L"ISO image (*.iso)\0*.iso\0\0";
                f.Flags=OFN_FILEMUSTEXIST|OFN_NOCHANGEDIR|OFN_PATHMUSTEXIST;
                if(GetOpenFileNameW(&f)&&MessageBoxW(d,wide("Share this ISO read-only with "+s->target+
                    "?\nThe media connection may be unencrypted. Only use trusted images.").c_str(),
                    L"Experimental virtual CD",MB_YESNO|MB_DEFBUTTON2|MB_ICONWARNING)==IDYES)v.mount(file);
                break;
            }
            case Eject:v.media_detach();break;
            case QuitView:PostMessageW(d,WM_CLOSE,0,0);break;
        }
        return 0;
    }
    if(msg==WM_KEYDOWN||msg==WM_SYSKEYDOWN||msg==WM_KEYUP||msg==WM_SYSKEYUP){
        bool down=msg==WM_KEYDOWN||msg==WM_SYSKEYDOWN;
        if(wp==VK_F11||wp==VK_F12){
            if(down&&!(lp&(1L<<30)))SendMessage(d,WM_COMMAND,wp==VK_F11?Full:Capture,0);
            return 0;
        }
        if(input.capturing()){
            input.key(win_key((lp>>16)&255,lp&(1L<<24)),down);return 0;
        }
    }
    // No caption, so the toolbar strip is the move handle (click its background, not a button).
    if(!input.capturing()&&(msg==WM_LBUTTONDOWN||msg==WM_LBUTTONDBLCLK)&&GET_Y_LPARAM(lp)<Screen::bar){
        if(msg==WM_LBUTTONDBLCLK)SendMessageW(d,WM_COMMAND,MaxView,0);          // double-click = max/restore
        else{ReleaseCapture();SendMessageW(d,WM_NCLBUTTONDOWN,HTCAPTION,0);}    // drag the window
        return 0;
    }
    if(input.capturing()&&msg>=WM_MOUSEMOVE&&msg<=WM_MOUSEWHEEL){
        POINT p{GET_X_LPARAM(lp),GET_Y_LPARAM(lp)};RECT r{};GetClientRect(d,&r);
        int wheel=0;
        if(msg==WM_MOUSEWHEEL){ScreenToClient(d,&p);wheel=GET_WHEEL_DELTA_WPARAM(wp)/WHEEL_DELTA;}
        int mask=(wp&MK_LBUTTON?1:0)|(wp&MK_RBUTTON?2:0)|(wp&MK_MBUTTON?4:0);
        if(mask&&GetCapture()!=d)SetCapture(d);
        input.pointer(s->area(r.right,r.bottom),p.x,p.y,mask,wheel);
        if(!mask&&GetCapture()==d)ReleaseCapture();
        return 0;
    }
    if(msg==WM_CLOSE){
        release();
        if(v.media_active()&&MessageBoxW(d,L"Disconnect the virtual CD and close?",L"Avobuck",MB_YESNO|MB_DEFBUTTON2)!=IDYES)return 0;
        DestroyWindow(d);return 0;
    }
    if(msg==WM_DESTROY){
        KillTimer(d,1);screens.erase(s->target);SetWindowLongPtrW(d,GWLP_USERDATA,0);
        delete s;
        if(!busy&&online&&page==0)refresh();
        return 0;
    }
    return DefWindowProcW(d,msg,wp,lp);
}
void open_view_window(string target,string key,std::shared_ptr<Ticket> t){
    WNDCLASSW c{};c.hInstance=instance;c.lpfnWndProc=video_window;c.hCursor=LoadCursor(nullptr,IDC_ARROW);
    c.lpszClassName=L"AvobuckConsole";RegisterClassW(&c);
    auto s=new Screen;s->target=target;
    // No native caption: our toolbar already has minimize/maximize/full/disconnect, and
    // the title info lives in the taskbar label. WS_THICKFRAME keeps edge-resize; the
    // strip is the drag handle (see WM_LBUTTONDOWN). WS_EX_APPWINDOW keeps a taskbar button.
    auto w=CreateWindowExW(WS_EX_APPWINDOW,c.lpszClassName,wide(target).c_str(),
        WS_POPUP|WS_THICKFRAME|WS_SYSMENU|WS_MINIMIZEBOX|WS_MAXIMIZEBOX|WS_CLIPCHILDREN,
        100,80,1040,844,nullptr,nullptr,instance,s);
    if(!w){delete s;status("Viewer creation failed.");return;}
    screens[target]=w;
    if(family==Family::Legacy)
        s->viewer.start_legacy(host,legacy_config(host,key,legacyUser,legacyPass,legacyPort,legacyCascade,accumulate));
    else
        s->viewer.start_web(host,key,*t);
    ShowWindow(w,SW_SHOW);
    status("Console opened. Select another idle server for a second window.");
}
void begin_view(string target,string key){
    if(family==Family::Legacy){open_view_window(target,key,nullptr);return;}  // AVSP: no web ticket
    auto t=std::make_shared<Ticket>();
    job("Checking target and requesting a fresh session...",[t,target]{*t=open_target(*client,target);},
        [t,target,key]{open_view_window(target,key,t);});
}
