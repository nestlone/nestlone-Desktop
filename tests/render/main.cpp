#include "../../src/DesktopCanvas.cpp"
#include "../../src/Settings.h"
#include "../../src/Todo.h"
#include <cstdio>
class DragTestData final : public IDataObject {
    LONG refs=1;
public:
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID iid,void** value) override {
        if(!value)return E_POINTER;*value=nullptr;
        if(iid!=IID_IUnknown&&iid!=IID_IDataObject)return E_NOINTERFACE;
        *value=static_cast<IDataObject*>(this);AddRef();return S_OK;
    }
    ULONG STDMETHODCALLTYPE AddRef() override {return InterlockedIncrement(&refs);}
    ULONG STDMETHODCALLTYPE Release() override {LONG n=InterlockedDecrement(&refs);if(!n)delete this;return n;}
    HRESULT STDMETHODCALLTYPE GetData(FORMATETC*,STGMEDIUM*) override {return DV_E_FORMATETC;}
    HRESULT STDMETHODCALLTYPE GetDataHere(FORMATETC*,STGMEDIUM*) override {return E_NOTIMPL;}
    HRESULT STDMETHODCALLTYPE QueryGetData(FORMATETC*) override {return DV_E_FORMATETC;}
    HRESULT STDMETHODCALLTYPE GetCanonicalFormatEtc(FORMATETC*,FORMATETC*) override {return E_NOTIMPL;}
    HRESULT STDMETHODCALLTYPE SetData(FORMATETC*,STGMEDIUM*,BOOL) override {return E_NOTIMPL;}
    HRESULT STDMETHODCALLTYPE EnumFormatEtc(DWORD,IEnumFORMATETC**) override {return E_NOTIMPL;}
    HRESULT STDMETHODCALLTYPE DAdvise(FORMATETC*,DWORD,IAdviseSink*,DWORD*) override {return OLE_E_ADVISENOTSUPPORTED;}
    HRESULT STDMETHODCALLTYPE DUnadvise(DWORD) override {return OLE_E_ADVISENOTSUPPORTED;}
    HRESULT STDMETHODCALLTYPE EnumDAdvise(IEnumSTATDATA**) override {return OLE_E_ADVISENOTSUPPORTED;}
};
int main() {
    int argumentCount=0;LPWSTR* arguments=CommandLineToArgvW(GetCommandLineW(),&argumentCount);
    if(arguments&&argumentCount>1) {
        std::wstring line=arguments[1];for(int i=2;i<argumentCount;++i)line+=L" "+std::wstring(arguments[i]);
        if(wcscmp(arguments[1],L"--desktop-guard")==0){LocalFree(arguments);return nestlone::DesktopGuard(line.c_str());}
        if(wcscmp(arguments[1],L"--guard-test-owner")==0){LocalFree(arguments);return nestlone::DesktopProtectionTestOwner(line.c_str());}
        if(wcscmp(arguments[1],L"--guard-check-only")==0){LocalFree(arguments);return nestlone::RunDesktopProtectionChecks()?0:1;}
    }
    if(arguments)LocalFree(arguments);
    const bool recoveryPassed=nestlone::RunDesktopProtectionChecks();
    Gdiplus::GdiplusStartupInput input;ULONG_PTR token=0;
    if(Gdiplus::GdiplusStartup(&token,&input,nullptr)!=Gdiplus::Ok)return 1;
    int failures=0;auto check=[&](bool ok,const char* text){printf("%s %s\n",ok?"PASS":"FAIL",text);if(!ok)++failures;};
    check(recoveryPassed,"independent recovery handles forced exit and a hung owner without touching Explorer");
    {
        const HWND originalManager=nestlone::g_manager;
        nestlone::g_manager=CreateWindowExW(0,L"STATIC",L"",WS_POPUP,-30000,-30000,8,8,nullptr,nullptr,nullptr,nullptr);
        nestlone::g_iconWorker=std::make_shared<nestlone::IconWorker>(); // Simulate a decoder that never answers.
        auto placeholder=nestlone::LoadIconImage(L"::async-decoder-test",32);
        nestlone::LoadIconImage(L"::async-decoder-test",32);
        check(placeholder&&nestlone::g_iconWorker->pending.size()==1&&nestlone::g_iconWorker->jobs.size()==1,
            "a stalled icon decoder returns a placeholder immediately and deduplicates queued requests");
        nestlone::VisualIcon visual;visual.path=L"::async-decoder-test";visual.size=32;visual.image=placeholder;
        nestlone::g_visualIcons={visual};
        auto completed=std::make_shared<Gdiplus::Bitmap>(32,32,PixelFormat32bppPARGB);
        nestlone::g_iconWorker->ready[L"32:::async-decoder-test"]=completed;
        check(nestlone::CollectReadyIcons()&&nestlone::g_visualIcons[0].image==completed&&
            nestlone::g_iconWorker->pending.empty(),"completed background icons replace only the cached image without rebuilding layout");
        nestlone::StopIconWorker();nestlone::ReleaseVisualIcons();nestlone::g_iconCache.clear();
        DestroyWindow(nestlone::g_manager);nestlone::g_manager=originalManager;
    }
    check(nestlone::RunTodoRegressionChecks(),"todo persistence, due scheduling, manual dismissal and restart recovery");
    nestlone::Layout layout;nestlone::Box box;box.rect={20,20,300,220};box.title=L"Native";layout.boxes.push_back(box);
    std::vector<DWORD> low(320*240),high(low.size()),withItems(low.size());
    layout.opacity=20;check(nestlone::RenderPixels(low.data(),320,240,layout),"render background at 20%");
    layout.opacity=100;check(nestlone::RenderPixels(high.data(),320,240,layout),"render background at 100%");
    check((low[150*320+100]>>24)==51 && (high[150*320+100]>>24)==255,"only background opacity is rendered");
    layout.opacity=0;check(nestlone::RenderPixels(low.data(),320,240,layout),"render background at 0%");
    check((low[150*320+100]>>24)==0,"zero opacity removes only the box background");
    layout.opacity=100;layout.cornerRadius=0;check(nestlone::RenderPixels(low.data(),320,240,layout),"render square corners");
    // GDI+ uses edge coverage at the exact rectangle boundary; test one pixel inside it.
    check((low[21*320+21]>>24)==255,"zero corner setting fills the box corner");
    layout.cornerRadius=12;
    layout.boxes[0].items={L"C:\\anything.lnk",L"::virtual-item"};
    nestlone::RenderPixels(withItems.data(),320,240,layout);
    check(withItems==high,"adding icons to a box never draws their pixels or labels");
    check(low[0]==0 && high[0]==0,"outside boxes stays transparent");
    bool premultiplied=true;for(DWORD p:low){DWORD a=p>>24;if((p&255)>a||((p>>8)&255)>a||((p>>16)&255)>a)premultiplied=false;}
    check(premultiplied,"premultiplied alpha is valid");
    layout.boxes[0].collapsed=true;nestlone::RenderPixels(low.data(),320,240,layout);
    check(low[150*320+100]==0,"collapse removes only background body");
    nestlone::DesktopSnapshot snapshot;snapshot.readable=true;snapshot.iconMode=true;
    snapshot.spacing={80,96};snapshot.iconSize=32;
    auto beforeRefresh=snapshot;
    beforeRefresh.entries.push_back({L"item",L"Visible name"});
    auto afterRefresh=beforeRefresh;
    afterRefresh.applied=1;
    using nestlone::DesktopVisualChange;
    check(nestlone::CompareDesktopVisuals(beforeRefresh,afterRefresh)==DesktopVisualChange::None,
        "identical desktop contents skip repaint after move acknowledgement");
    afterRefresh.entries[0].position.x=24;
    check(nestlone::CompareDesktopVisuals(beforeRefresh,afterRefresh)==DesktopVisualChange::Geometry,
        "desktop item movement updates geometry");
    afterRefresh.entries[0].displayName=L"Updated name";
    check(nestlone::CompareDesktopVisuals(beforeRefresh,afterRefresh)==DesktopVisualChange::Items,
        "desktop display name change repaints even with identical paths");
    {
        nestlone::Layout refreshLayout;
        nestlone::Box root,tab;root.id=L"refresh-root";tab.id=L"refresh-tab";
        root.activeTabId=tab.id;tab.groupId=root.id;
        root.items={L"C:\\refresh-root.txt"};tab.items={L"C:\\refresh-tab.txt"};
        refreshLayout.boxes={root,tab};nestlone::g_layout=&refreshLayout;
        auto original=snapshot;
        original.entries={{root.items[0],L"Root"},{tab.items[0],L"Tab"},{L"C:\\refresh-desktop.txt",L"Desktop",{120,220}}};
        nestlone::g_snapshot=original;
        auto reordered=original;std::reverse(reordered.entries.begin(),reordered.entries.end());
        for(auto& entry:reordered.entries)entry.position={900,800};
        nestlone::ApplyDesktopSnapshot(std::move(reordered));
        const auto saved=nestlone::VisualPosition(L"C:\\refresh-desktop.txt");
        check(saved.x==120&&saved.y==220,"refresh preserves desktop coordinates instead of Explorer's rearrangement");
        check(refreshLayout.boxes[0].items==root.items&&refreshLayout.boxes[1].items==tab.items&&
            refreshLayout.boxes[0].activeTabId==tab.id,"refresh retains grouped ownership and active tab");
        nestlone::RebuildVisualIcons();
        check(nestlone::g_visualIcons.size()==2&&
            std::none_of(nestlone::g_visualIcons.begin(),nestlone::g_visualIcons.end(),[&](const auto& icon){return icon.path==root.items[0];}),
            "refresh keeps inactive tab icons hidden");
        auto unreadable=original;unreadable.readable=false;unreadable.entries.clear();
        nestlone::ApplyDesktopSnapshot(std::move(unreadable));
        check(nestlone::g_snapshot.entries.size()==3,"an unreadable refresh cannot erase the presented desktop");
        auto empty=original;empty.entries.clear();nestlone::ApplyDesktopSnapshot(std::move(empty));
        auto returned=original;for(auto& entry:returned.entries)entry.position={700,600};
        nestlone::ApplyDesktopSnapshot(std::move(returned));
        const auto restored=nestlone::VisualPosition(L"C:\\refresh-desktop.txt");
        check(restored.x==120&&restored.y==220&&refreshLayout.desktop.size()==1&&
            refreshLayout.boxes[1].items==tab.items,"items returning after enumeration rebuild retain their placement and owner");
        nestlone::ReleaseVisualIcons();nestlone::FinishQueuedLayoutSave(false);
        nestlone::g_snapshot={};nestlone::g_layout=nullptr;
    }
    nestlone::Box grid;grid.rect={103,57,387,300};grid.iconView=true;
    for(int i=0;i<7;++i){nestlone::DesktopEntry e;e.path=std::to_wstring(i);snapshot.entries.push_back(e);grid.items.push_back(e.path);}
    grid.rect=nestlone::FitGrid(grid,snapshot);
    auto moves=nestlone::GridMoves(grid,snapshot);
    check(moves.size()==7,"grid retains every native item");
    check(moves[0].position.y==57+nestlone::HeaderHeight()+12,"grid starts below header with padding");
    check(moves[3].position.y==moves[0].position.y+96,"three columns wrap relative to box width");
    bool inside=true;
    for(const auto& m:moves)if(m.position.x-24<grid.rect.left+12 || m.position.x-24+80>grid.rect.right-12 || m.position.y+96>grid.rect.bottom-24)inside=false;
    check(inside,"complete icon and label cells stay inside padding and away from grip");
    grid.rect.right=grid.rect.left+184;grid.rect.bottom=grid.rect.top+100;
    grid.rect=nestlone::FitGrid(grid,snapshot);moves=nestlone::GridMoves(grid,snapshot);
    check(moves[2].position.y==moves[0].position.y+96,"narrow box adapts to two columns");
    check(grid.rect.bottom>=moves.back().position.y+96+24,"minimum height prevents clipped final row");
    RECT original=grid.rect;OffsetRect(&grid.rect,31,19);auto translated=nestlone::GridMoves(grid,snapshot);
    check(translated[0].position.x==moves[0].position.x+31 && translated[0].position.y==moves[0].position.y+19,"box grid is independent of desktop grid origin");

    nestlone::Layout ownership;nestlone::Box first;first.id=L"first";nestlone::Box second;second.id=L"second";
    first.items={L"C:\\DeskBox\\one.lnk"};second.items={L"C:\\DeskBox\\two.lnk"};
    ownership.boxes={first,second};ownership.desktop.push_back({L"C:\\DeskBox\\one.lnk",{10,20}});
    check(nestlone::AssignDesktopItem(ownership,L"C:\\DeskBox\\one.lnk",1,{30,40}),"move item into another box");
    check(ownership.boxes[0].items.empty() && ownership.boxes[1].items.size()==2,"item has one box owner after reassignment");
    check(ownership.desktop.empty(),"box assignment removes stale desktop placement");
    check(nestlone::AssignDesktopItem(ownership,L"C:\\DeskBox\\one.lnk",-1,{130,140}),"move item back to desktop");
    check(ownership.boxes[1].items.size()==1 && ownership.desktop.size()==1 && ownership.desktop[0].point.x==130,"desktop assignment removes box ownership and stores position");
    {
        nestlone::Layout dragLayout;
        nestlone::Box root,tab;root.id=L"drop-root";root.activeTabId=L"drop-tab";root.rect={300,50,680,420};
        tab.id=L"drop-tab";tab.groupId=root.id;tab.rect=root.rect;
        dragLayout.boxes={root,tab};
        const std::wstring path=L"::drag-test-one",other=L"::drag-test-two";
        dragLayout.desktop={{path,{50,60}},{other,{130,60}}};
        nestlone::g_layout=&dragLayout;nestlone::g_visible=true;
        nestlone::g_snapshot=snapshot;nestlone::g_snapshot.entries={{path,L"One",{50,60}},{other,L"Two",{130,60}}};
        nestlone::g_visualDirty=true;nestlone::PaintAll();
        auto prepare=[&]() {
            nestlone::g_shellDrag=std::make_unique<nestlone::ShellDragContext>();
            nestlone::g_shellDrag->data.Attach(new DragTestData);
            nestlone::g_shellDrag->starts={{path,{50,60}},{other,{130,60}}};
            nestlone::g_shellDrag->anchor=path;
            nestlone::g_shellDrag->mouse={55+GetSystemMetrics(SM_XVIRTUALSCREEN),65+GetSystemMetrics(SM_YVIRTUALSCREEN)};
        };
        auto screen=[](LONG x,LONG y){return POINTL{x+GetSystemMetrics(SM_XVIRTUALSCREEN),y+GetSystemMetrics(SM_YVIRTUALSCREEN)};};
        nestlone::CanvasDropTarget drop;
        prepare();DWORD effect=DROPEFFECT_MOVE;
        drop.DragEnter(nestlone::g_shellDrag->data.Get(),MK_LBUTTON,screen(400,220),&effect);
        check(effect==DROPEFFECT_MOVE&&dragLayout.boxes[1].items.empty()&&dragLayout.desktop.size()==2,
            "OLE hover over a box does not change ownership before release");
        drop.DragLeave();
        check(nestlone::g_shellDrag&&dragLayout.desktop.size()==2,
            "passing through another window retains the original drag context");
        nestlone::VisualIcon rejected;rejected.path=L"::invalid-drop-target";rejected.hit={700,500,760,560};
        nestlone::g_visualIcons.push_back(rejected);
        effect=DROPEFFECT_MOVE;
        drop.DragEnter(nestlone::g_shellDrag->data.Get(),MK_LBUTTON,screen(720,520),&effect);
        effect=DROPEFFECT_MOVE;
        drop.DragOver(MK_LBUTTON,screen(400,220),&effect);
        check(effect==DROPEFFECT_MOVE&&dragLayout.desktop.size()==2,
            "a rejected hovered icon does not lose drag data when returning to a box");
        drop.DragLeave();nestlone::g_visualIcons.pop_back();
        effect=DROPEFFECT_MOVE;
        drop.DragEnter(nestlone::g_shellDrag->data.Get(),MK_LBUTTON,screen(750,450),&effect);
        effect=DROPEFFECT_MOVE;
        drop.Drop(nestlone::g_shellDrag->data.Get(),0,screen(400,220),&effect);
        check(nestlone::g_shellDrag->handled&&effect==DROPEFFECT_MOVE&&dragLayout.boxes[1].items.size()==2&&
            dragLayout.boxes[0].items.empty()&&dragLayout.desktop.empty(),
            "returning from another window drops all selected icons into the active tab at the final release point");
        nestlone::g_shellDrag.reset();
        prepare();effect=DROPEFFECT_MOVE;
        drop.DragEnter(nestlone::g_shellDrag->data.Get(),MK_LBUTTON,screen(750,450),&effect);
        drop.DragLeave();
        check(!nestlone::g_shellDrag->handled&&dragLayout.boxes[1].items.size()==2,
            "leaving or cancelling an OLE drag never removes source ownership");
        effect=DROPEFFECT_MOVE;
        drop.DragEnter(nestlone::g_shellDrag->data.Get(),MK_LBUTTON,screen(400,220),&effect);
        effect=DROPEFFECT_MOVE;drop.Drop(nestlone::g_shellDrag->data.Get(),0,screen(750,450),&effect);
        check(nestlone::g_shellDrag->handled&&dragLayout.boxes[1].items.empty()&&dragLayout.desktop.size()==2,
            "returning to desktop empty space preserves both files and places their icons");
        nestlone::g_shellDrag.reset();
        nestlone::DesktopDragSource source;
        check(source.QueryContinueDrag(TRUE,MK_LBUTTON)==DRAGDROP_S_CANCEL&&
            source.QueryContinueDrag(FALSE,MK_LBUTTON)==S_OK&&source.QueryContinueDrag(FALSE,0)==DRAGDROP_S_DROP,
            "native source waits for release and supports Escape cancellation");
        check(!nestlone::ShouldRemoveShellSource(DRAGDROP_S_CANCEL,DROPEFFECT_MOVE,false)&&
            !nestlone::ShouldRemoveShellSource(DRAGDROP_S_DROP,DROPEFFECT_MOVE,true)&&
            !nestlone::ShouldRemoveShellSource(DRAGDROP_S_DROP,DROPEFFECT_COPY,false)&&
            nestlone::ShouldRemoveShellSource(DRAGDROP_S_DROP,DROPEFFECT_MOVE,false),
            "source cleanup occurs only after a successful external move, never cancellation or internal collection");
        dragLayout.boxes[0].collapsed=true;
        check(!nestlone::DropBoxAt({400,220}),"collapsed groups do not collect invisible drops");
        nestlone::FinishQueuedLayoutSave(false);nestlone::CancelDesktopMoves();nestlone::g_moves.clear();nestlone::g_pending=0;
        nestlone::ReleaseVisualIcons();nestlone::g_snapshot={};nestlone::g_layout=nullptr;nestlone::g_iconDrag=-1;nestlone::g_iconDragStart.clear();
    }
    nestlone::Box list;list.rect={10,10,220,80};list.items={L"0",L"1"};list.iconView=false;auto listRect=nestlone::FitGrid(list,snapshot);check(listRect.bottom>=list.rect.top+nestlone::HeaderHeight()+16+2*nestlone::HeaderHeight(),"list view expands one row per item");check(nestlone::BoxSlot(list,{20,list.rect.top+nestlone::HeaderHeight()+10})==0,"list view hit testing uses rows");
    nestlone::Layout groups;
    nestlone::Box a,b,c;a.id=L"a";a.title=L"A";a.groupTitle=L"Group";a.activeTabId=L"c";
    b.id=L"b";b.title=L"B";b.groupId=L"a";c.id=L"c";c.title=L"C";c.groupId=L"a";groups.boxes={a,b,c};nestlone::g_layout=&groups;
    nestlone::ReorderTab(groups.boxes[0],3);
    auto ordered=nestlone::GroupTabs(groups.boxes[0]);
    check(ordered[0]->id==L"b"&&ordered[1]->id==L"c"&&ordered[2]->id==L"a","root tab can move to end without changing group root");
    check(groups.boxes[0].activeTabId==L"c"&&groups.boxes[1].groupId==L"a","tab sorting preserves active content and group ownership");
    nestlone::ReorderTab(groups.boxes[2],0);ordered=nestlone::GroupTabs(groups.boxes[0]);
    check(ordered[0]->id==L"c"&&ordered[1]->id==L"b"&&ordered[2]->id==L"a","member can move from middle to first");
    nestlone::ReorderTab(groups.boxes[2],1);ordered=nestlone::GroupTabs(groups.boxes[0]);
    check(ordered[0]->id==L"c","drop beside original slot keeps order");
    const int headerHeight=nestlone::HeaderHeight();
    const int groupWidth=groups.boxes[0].rect.right-groups.boxes[0].rect.left;
    bool groupTitle=false;
    check(nestlone::HeaderRenameTarget(groups.boxes[0],{40,headerHeight/2},groupTitle)==&groups.boxes[0]&&groupTitle,
        "double clicking group title targets the group name");
    for(size_t i=0;i<ordered.size();++i) {
        const LONG left=static_cast<LONG>(i*groupWidth/ordered.size());
        check(nestlone::HeaderRenameTarget(groups.boxes[0],{left,headerHeight+2},groupTitle)==ordered[i]&&!groupTitle,
            "each tab boundary targets its own box after reordering");
        const RECT editRect=nestlone::BoxRenameRect(*ordered[i],false);
        check(editRect.left==groups.boxes[0].rect.left+left+4&&editRect.top>groups.boxes[0].rect.top+headerHeight,
            "tab editor is positioned over the second-row label");
    }
    check(!nestlone::HeaderRenameTarget(groups.boxes[0],{groupWidth-1,2},groupTitle),
        "header buttons do not trigger renaming");
    nestlone::g_instance=GetModuleHandleW(nullptr);
    nestlone::BeginRename(groups.boxes[2]);
    DWORD selectionStart=99,selectionEnd=99;
    SendMessageW(nestlone::g_edit,EM_GETSEL,reinterpret_cast<WPARAM>(&selectionStart),reinterpret_cast<LPARAM>(&selectionEnd));
    check(nestlone::g_edit&&selectionStart==0&&selectionEnd==1,
        "tab rename selects the full existing name");
    SendMessageW(nestlone::g_edit,EM_REPLACESEL,TRUE,reinterpret_cast<LPARAM>(L"Renamed tab"));
    SendMessageW(nestlone::g_edit,WM_KEYDOWN,VK_RETURN,0);
    check(!nestlone::g_edit&&groups.boxes[2].title==L"Renamed tab"&&groups.boxes[0].groupTitle==L"Group"&&
        groups.boxes[0].activeTabId==L"c","Enter saves only the tab name while retaining group and selection");
    nestlone::BeginRename(groups.boxes[2]);
    SendMessageW(nestlone::g_edit,EM_REPLACESEL,TRUE,reinterpret_cast<LPARAM>(L"Cancelled"));
    SendMessageW(nestlone::g_edit,WM_KEYDOWN,VK_ESCAPE,0);
    check(groups.boxes[2].title==L"Renamed tab"&&!nestlone::g_edit,"Escape cancels tab renaming");
    nestlone::Layout::Widget savedNote,legacyWeather;
    savedNote.id=L"saved-note";savedNote.text=L"保留这张便签";savedNote.locked=true;
    savedNote.closed=true;savedNote.color=RGB(248,231,233);
    legacyWeather.id=L"old-weather";legacyWeather.type=L"weather";
    groups.widgets={savedNote,legacyWeather};
    groups.autoOrganize=true;
    groups.autoRules={{L"a",false,L".pdf; DOCX;zip"},{L"b",true,L"*",false}};
    check(nestlone::MatchesAutoRule(groups.autoRules[0],false,L".docx")&&
        !nestlone::MatchesAutoRule(groups.autoRules[0],false,L".doc"),"auto rules match complete suffixes without case sensitivity");
    check(!nestlone::MatchesAutoRule(groups.autoRules[1],true,L"")&&
        !nestlone::MatchesAutoRule(groups.autoRules[0],true,L".pdf"),"automatic classification respects disabled rules and folder matching");
    check(nestlone::SaveLayout(groups),"sorted layout saves to isolated test file");
    groups=nestlone::LoadLayout();ordered=nestlone::GroupTabs(groups.boxes[0]);
    check(groups.widgets.size()==1&&groups.widgets[0].id==savedNote.id&&
        groups.widgets[0].text==savedNote.text&&groups.widgets[0].locked&&
        groups.widgets[0].closed&&groups.widgets[0].color==savedNote.color,
        "note text, color, lock and closed state survive reload");
    check(groups.autoOrganize&&groups.autoRules.size()==2&&groups.autoRules[0].enabled&&!groups.autoRules[1].enabled,
        "automatic classification and rule checkbox state survive reload");
    check(ordered[0]->id==L"c"&&ordered[2]->id==L"a"&&groups.boxes[0].activeTabId==L"c","saved tab order and active selection survive reload");
    nestlone::DetachTab(groups.boxes[0]);
    check(groups.boxes[2].groupId.empty()&&groups.boxes[1].groupId==L"c","detaching reordered root promotes first remaining visual tab");
    groups.boxes={a,b,c};
    nestlone::DetachTab(groups.boxes[0]);
    check(groups.boxes[0].groupId.empty()&&!nestlone::HasGroupTabs(groups.boxes[0]),"first tab detaches independently");
    check(groups.boxes[1].groupId.empty()&&groups.boxes[2].groupId==L"b","remaining tabs receive a new root");
    check(groups.boxes[1].groupTitle==L"Group"&&groups.boxes[1].activeTabId==L"c","root promotion preserves title and active tab");
    nestlone::DetachTab(groups.boxes[2]);
    check(groups.boxes[2].groupId.empty()&&groups.boxes[1].activeTabId.empty(),"active member detaches and remaining root becomes active");
    for(auto& member:groups.boxes)member.selected=true;
    nestlone::PrepareBoxDrag(groups.boxes[0]);
    check(nestlone::g_boxDragStart.size()==1&&nestlone::g_boxDragStart[0].first==L"a"&&
        !groups.boxes[1].selected&&!groups.boxes[2].selected,
        "normal drag excludes unrelated boxes even when every box has stale selection");
    groups.boxes={a,b,c};
    nestlone::PrepareBoxDrag(groups.boxes[1]);
    check(nestlone::g_boxDragStart.size()==3,"dragging a group captures only its own members");
    nestlone::DetachTab(groups.boxes[2]);
    nestlone::PrepareBoxDrag(groups.boxes[2]);
    check(nestlone::g_boxDragStart.size()==1&&nestlone::g_boxDragStart[0].first==L"c"&&
        !groups.boxes[0].selected&&!groups.boxes[1].selected,
        "detached tab drag clears former group selection");
    nestlone::g_boxDragStart.clear();
    groups.boxes={a,b,c};
    groups.boxes[0].items={L"cached-item"};
    nestlone::VisualIcon cached;cached.path=L"cached-item";
    nestlone::g_previewGroup=L"a";
    check(!nestlone::RenderIconInCurrentPass(cached),"moving group icons excluded from static desktop");
    nestlone::g_renderOnlyGroup=L"a";
    check(nestlone::RenderIconInCurrentPass(cached),"moving group icons included in drag cache");
    cached.path=L"loose-item";
    check(!nestlone::RenderIconInCurrentPass(cached),"loose desktop icons excluded from drag cache");
    nestlone::g_renderOnlyGroup.clear();nestlone::g_previewGroup.clear();
    check(nestlone::RenderIconInCurrentPass(cached),"normal rendering restored after drag");
    nestlone::g_layout=nullptr;
    RECT work{0,0,1920,1040};
    auto bounded=nestlone::ConstrainBoxToWorkArea({-100,-80,300,220},work,64);
    check(bounded.left==0&&bounded.top==0&&bounded.right==400,"offscreen title is recovered without resizing");
    bounded=nestlone::ConstrainBoxToWorkArea({1800,1000,2200,1300},work,64);
    check(bounded.right==1920&&bounded.top==976&&bounded.bottom==1276,"only title stays above taskbar while content extends below screen");
    bounded=nestlone::ConstrainBoxToWorkArea({100,300,500,1300},work,64);
    check(bounded.top==300&&bounded.bottom==1300,"near-screen-height box can move vertically without body clamping");
    bounded=nestlone::ConstrainBoxToWorkArea({-200,1100,2300,2600},work,64);
    check(bounded.left==0&&bounded.top==976,"oversized box retains accessible title");
    const RECT noteWork{0,0,1366,728},settingsBounds{200,80,940,700};
    const RECT beside=nestlone::NewNoteRect(noteWork,settingsBounds,20);
    RECT noteOverlap{};
    check(beside.left>settingsBounds.right&&!IntersectRect(&noteOverlap,&beside,&settingsBounds),
        "new note is positioned beside the settings window when space is available");
    const RECT smallerWork{0,0,800,600};
    const RECT fallback=nestlone::NewNoteRect(smallerWork,smallerWork,20);
    check(fallback.left>=0&&fallback.top>=0&&fallback.right<=800&&fallback.bottom<=600,
        "new note still fits the work area when settings fills the screen");
    // Exercise real note HWND creation without attaching to Explorer.
    nestlone::Layout widgets;
    nestlone::Layout::Widget firstNote;firstNote.id=L"first-note";firstNote.rect={20,20,280,170};
    widgets.widgets.push_back(firstNote);nestlone::g_layout=&widgets;
    nestlone::g_instance=GetModuleHandleW(nullptr);nestlone::g_visible=false;
    HWND host=CreateWindowExW(0,L"STATIC",L"test",WS_POPUP,0,0,800,600,nullptr,nullptr,nestlone::g_instance,nullptr);
    nestlone::g_host.defviewParent=host;
    HWND background=CreateWindowExW(WS_EX_NOACTIVATE|WS_EX_TOOLWINDOW,L"STATIC",L"background",WS_POPUP,0,0,800,600,nullptr,nullptr,nestlone::g_instance,nullptr);
    nestlone::g_background=background;nestlone::g_host.defview=host;
    {
        auto& backgroundCache=nestlone::g_paintBuffers[background];
        backgroundCache=std::make_unique<nestlone::PaintBuffer>();
        check(backgroundCache->Ensure(800,600),"drag background cache is available");
        auto* pixels=static_cast<DWORD*>(backgroundCache->pixels);
        pixels[0]=0x12345678;
        HWND preview=CreateWindowExW(WS_EX_LAYERED|WS_EX_TRANSPARENT,L"STATIC",L"preview",
            WS_CHILD,10,10,80,60,background,nullptr,nestlone::g_instance,nullptr);
        nestlone::g_dragPreview=preview;
        nestlone::PaintWindow(background);
        nestlone::DecorationProc(background,WM_PAINT,0,0);
        check(pixels[0]==0x12345678,"drag-time paint requests retain the background pixels");
        nestlone::Box moving;moving.id=L"moving";moving.rect={40,50,120,110};
        HWND sibling=CreateWindowExW(0,L"STATIC",L"sibling",WS_CHILD,0,0,10,10,background,nullptr,nestlone::g_instance,nullptr);
        const HWND above=GetWindow(preview,GW_HWNDPREV);
        nestlone::MoveDragPreview(moving);
        RECT moved{};GetWindowRect(preview,&moved);MapWindowPoints(nullptr,background,reinterpret_cast<POINT*>(&moved),2);
        check(moved.left==40&&moved.top==50&&GetWindow(preview,GW_HWNDPREV)==above,
            "moving a cached preview preserves its sibling stacking");
        nestlone::EndDragPreview();
        check(!IsWindow(preview)&&!nestlone::g_dragPreview&&pixels[0]!=0x12345678,
            "ending a drag restores the formal surface before removing the preview");
        DestroyWindow(sibling);nestlone::g_paintBuffers.erase(background);
    }
    check(!nestlone::CanvasCreateNote(background)&&widgets.widgets.size()==1,
        "creating a note while the desktop is hidden does not add an invisible entry");
    HWND normal=CreateWindowExW(WS_EX_NOACTIVATE|WS_EX_TOOLWINDOW,L"STATIC",L"normal app",WS_POPUP,0,0,10,10,nullptr,nullptr,nestlone::g_instance,nullptr);
    SetWindowPos(host,HWND_BOTTOM,0,0,0,0,SWP_NOMOVE|SWP_NOSIZE|SWP_NOACTIVATE);
    HWND beforeDesktop=GetWindow(host,GW_HWNDPREV);
    SetWindowPos(normal,beforeDesktop,0,0,0,0,SWP_NOMOVE|SWP_NOSIZE|SWP_NOACTIVATE);
    nestlone::g_visible=true;nestlone::UpdateSurfaceVisibility();
    check(GetWindow(background,GW_OWNER)==nullptr,"desktop canvas has no external Explorer owner");
    check(GetWindow(background,GW_HWNDNEXT)==host&&GetWindow(background,GW_HWNDPREV)==normal,"canvas stays below app and above desktop");
    check(IsWindowVisible(background),"foreground app does not hide desktop canvas");
    nestlone::g_visible=false;nestlone::UpdateSurfaceVisibility();
    check(!IsWindowVisible(background),"explicit hide still hides canvas");
    WNDCLASSW wc{};wc.hInstance=nestlone::g_instance;wc.lpfnWndProc=nestlone::WidgetProc;wc.lpszClassName=L"nestlone-D.Widget";RegisterClassW(&wc);
    nestlone::SyncWidgets();
    check(nestlone::g_widgets.size()==1,"first widget creates without another component");
    HWND firstWidget=nestlone::g_widgets.front()->window;
    check(GetParent(firstWidget)==nullptr&&GetAncestor(firstWidget,GA_ROOT)==firstWidget,
        "note has its own top-level paint surface");
    check((GetWindowLongPtrW(firstWidget,GWL_STYLE)&WS_VISIBLE)==0,"creating while hidden does not reveal widget");
    widgets.widgets[0].text=std::wstring(4500,L'便');
    nestlone::SyncWidgets();
    check(nestlone::NoteText(nestlone::g_widgets[0]->edit)==widgets.widgets[0].text&&
        !nestlone::g_widgets[0]->pendingSave,"restoring a long note updates the existing editor");
    SendMessageW(firstWidget,WM_LBUTTONDOWN,MK_LBUTTON,MAKELPARAM(30,15));
    check(nestlone::g_widgets[0]->dragging&&GetCapture()==firstWidget,"first component title captures drag immediately");
    // Simulate cursor displacement without moving the user's physical pointer.
    nestlone::g_widgets[0]->mouse.x-=40;nestlone::g_widgets[0]->mouse.y-=30;
    SendMessageW(firstWidget,WM_MOUSEMOVE,MK_LBUTTON,MAKELPARAM(70,45));
    check(widgets.widgets[0].rect.left==60&&widgets.widgets[0].rect.top==50,"first component drag moves in both axes");
    nestlone::g_widgets[0]->dragging=false;ReleaseCapture();
    const HWND lock=GetDlgItem(firstWidget,nestlone::kNoteLock);
    SendMessageW(firstWidget,WM_COMMAND,MAKEWPARAM(nestlone::kNoteLock,BN_CLICKED),reinterpret_cast<LPARAM>(lock));
    SendMessageW(firstWidget,WM_LBUTTONDOWN,MK_LBUTTON,MAKELPARAM(30,15));
    RECT firstBounds{};GetWindowRect(firstWidget,&firstBounds);
    const LPARAM resizePoint=MAKELPARAM(firstBounds.right-2,firstBounds.bottom-2);
    check(widgets.widgets[0].locked&&!nestlone::g_widgets[0]->dragging&&
        !IsWindowEnabled(GetDlgItem(firstWidget,nestlone::kNoteColor))&&
        SendMessageW(firstWidget,WM_NCHITTEST,0,resizePoint)==HTCLIENT,
        "locking blocks move, resize and color changes");
    SendMessageW(firstWidget,WM_COMMAND,MAKEWPARAM(nestlone::kNoteLock,BN_CLICKED),reinterpret_cast<LPARAM>(lock));
    check(SendMessageW(firstWidget,WM_NCHITTEST,0,resizePoint)==HTBOTTOMRIGHT,
        "unlocked note exposes native resize handles");
    SetWindowPos(firstWidget,nullptr,0,0,320,210,SWP_NOMOVE|SWP_NOZORDER|SWP_NOACTIVATE);
    SendMessageW(firstWidget,WM_EXITSIZEMOVE,0,0);
    check(widgets.widgets[0].rect.right-widgets.widgets[0].rect.left==320&&
        widgets.widgets[0].rect.bottom-widgets.widgets[0].rect.top==210,
        "resized dimensions are stored in the note model");
    nestlone::Layout::Widget note;note.id=L"note-test";note.type=L"note";note.rect={300,20,560,250};widgets.widgets.push_back(note);
    nestlone::SyncWidgets();check(nestlone::g_widgets.size()==2,"second widget does not replace first");
    RECT editor{};GetClientRect(nestlone::g_widgets[1]->edit,&editor);check(editor.right>200&&editor.bottom>150,"note editor is sized on first creation");
    check(GetParent(firstWidget)==GetParent(nestlone::g_widgets[1]->window),"components remain same-level desktop siblings");
    nestlone::g_visible=true;nestlone::SyncWidgets();check((GetWindowLongPtrW(firstWidget,GWL_STYLE)&WS_VISIBLE)!=0,"hidden widget can be shown again");
    const HWND firstEditor=nestlone::g_widgets[0]->edit;
    const LONG_PTR editStyle=GetWindowLongPtrW(firstEditor,GWL_STYLE);
    check(!(editStyle&(WS_HSCROLL|WS_VSCROLL|ES_AUTOHSCROLL)),
        "note editor wraps text without standard scroll bars");
    const auto narrowLines=SendMessageW(firstEditor,EM_GETLINECOUNT,0,0);
    SetWindowPos(firstWidget,nullptr,0,0,450,210,SWP_NOMOVE|SWP_NOZORDER|SWP_NOACTIVATE);
    check(SendMessageW(firstEditor,EM_GETLINECOUNT,0,0)<narrowLines,
        "widening a note immediately reflows long text");
    ValidateRect(firstWidget,nullptr);ValidateRect(firstEditor,nullptr);
    SetWindowPos(firstWidget,nullptr,0,0,324,214,SWP_NOMOVE|SWP_NOZORDER|SWP_NOACTIVATE);
    check(GetUpdateRect(firstWidget,nullptr,FALSE)&&GetUpdateRect(firstEditor,nullptr,FALSE),
        "resizing invalidates both the note surface and the editor");
    SendMessageW(firstWidget,WM_EXITSIZEMOVE,0,0);
    const auto scroll=nestlone::ReadNoteScroll(*nestlone::g_widgets[0]);
    check(scroll.last>0&&scroll.thumb.right-scroll.thumb.left==3,
        "overflowing notes use a three-pixel vertical thumb");
    nestlone::ScrollNoteTo(*nestlone::g_widgets[0],scroll,scroll.last);
    check(SendMessageW(firstEditor,EM_GETFIRSTVISIBLELINE,0,0)>0,
        "the vertical thumb can scroll the wrapped editor");
    check(nestlone::ReadNoteScroll(*nestlone::g_widgets[1]).last==0,
        "short notes do not show a scroll thumb");
    nestlone::UpdateSurfaceVisibility();
    check(GetWindow(background,GW_HWNDPREV)==firstWidget&&GetWindow(firstWidget,GW_HWNDPREV)==nestlone::g_widgets[1]->window,
        "idle notes are positioned together directly above the desktop canvas");
    const HWND closeNote=GetDlgItem(firstWidget,nestlone::kNoteClose);
    SendMessageW(firstWidget,WM_COMMAND,MAKEWPARAM(nestlone::kNoteClose,BN_CLICKED),reinterpret_cast<LPARAM>(closeNote));
    nestlone::UpdateSurfaceVisibility();
    check(widgets.widgets[0].closed&&!IsWindowVisible(firstWidget)&&widgets.widgets[0].text.size()==4500,
        "closing a note hides it and keeps its text");
    check(nestlone::CanvasShowNote(firstNote.id)&&!widgets.widgets[0].closed&&IsWindowVisible(firstWidget),
        "a closed note can be shown again by ID");
    check(nestlone::CanvasCreateNote(normal)&&widgets.widgets.size()==3&&nestlone::g_widgets.size()==3,
        "new note command creates a visible editor on the desktop surface");
    nestlone::ShowSettings(nestlone::g_instance,host,&widgets);
    const HWND settings=GetActiveWindow();
    const bool settingsOpen=db::ClassOf(settings)==L"nestlone-D.Settings";
    check(settingsOpen,"settings window opens with the notes page");
    if(settingsOpen) {
        check(!(GetWindowLongPtrW(settings,GWL_EXSTYLE)&WS_EX_TOOLWINDOW)&&
            GetWindow(settings,GW_OWNER)==host,"settings uses a standard caption and stays owned by the tray window");
        SetActiveWindow(settings);
        SendMessageW(firstWidget,WM_CLOSE,0,0);
        SendMessageW(GetDlgItem(settings,2205),BM_CLICK,0,0);
        const HWND createNote=GetDlgItem(settings,2601);
        const HWND noteList=GetDlgItem(settings,2605);
        check(IsWindowVisible(createNote)&&ListView_GetItemCount(noteList)==3,
            "notes page exposes the new note button and includes closed notes");
        SetDlgItemTextW(settings,2606,L"便便");
        check(ListView_GetItemCount(noteList)==1&&nestlone::NoteText(GetDlgItem(settings,2607)).size()==4500,
            "note search finds text and shows a full preview");
        SendMessageW(GetDlgItem(settings,2604),BM_CLICK,0,0);
        check(!widgets.widgets[0].closed&&IsWindowVisible(firstWidget),
            "show on desktop reopens the selected note");
        SetActiveWindow(settings);
        SendMessageW(createNote,BM_CLICK,0,0);
        check(widgets.widgets.size()==4&&nestlone::g_widgets.size()==4&&ListView_GetItemCount(noteList)==4,
            "new note button creates a desktop note and refreshes the list");
        SendMessageW(GetDlgItem(settings,2206),BM_CLICK,0,0);
        HWND todoPage=FindWindowExW(settings,nullptr,L"nestlone-D.TodoPage",nullptr);
        check(todoPage&&IsWindowVisible(todoPage)&&!IsWindowVisible(createNote),
            "todo navigation shows its own page and hides note controls");
        SendMessageW(GetDlgItem(settings,2205),BM_CLICK,0,0);
        check(!IsWindowVisible(todoPage)&&IsWindowVisible(createNote),
            "leaving todo page restores notes without overlapping controls");
        SendMessageW(GetDlgItem(settings,2207),BM_CLICK,0,0);
        HWND apiPage=FindWindowExW(settings,nullptr,L"nestlone-D.ApiPage",nullptr);
        check(apiPage&&IsWindowVisible(apiPage)&&!IsWindowVisible(todoPage)&&!IsWindowVisible(createNote),
            "API navigation has an independent page without overlapping notes or todos");
        SendMessageW(settings,WM_SYSCOMMAND,SC_CLOSE,0);
        check(!IsWindow(settings)&&nestlone::g_widgets.size()==4,
            "system close closes settings while keeping desktop notes");
    }
    nestlone::CloseSettings();
    widgets.widgets.clear();nestlone::SyncWidgets();check(nestlone::g_widgets.empty()&&!IsWindow(firstWidget)&&nestlone::g_paintBuffers.empty(),"clear removes component HWNDs and cached buffers");
    DestroyWindow(normal);DestroyWindow(background);DestroyWindow(host);nestlone::g_background=nullptr;nestlone::g_host={};nestlone::g_layout=nullptr;
    nestlone::StopIconWorker();nestlone::g_iconCache.clear();nestlone::g_placeholders.clear();
    Gdiplus::GdiplusShutdown(token);return failures?1:0;
}
