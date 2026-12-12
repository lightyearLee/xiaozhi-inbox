#include "forest_inbox_ui.h"
#include "forest_theme.h"
#include <cstdio>

namespace {
constexpr int TextWidth=216;

std::vector<std::string> Lines(const std::string& input, int width) {
    std::vector<std::string> out(1);
    int current=0;
    const auto* font=&font_puhui_20_4;
    for (size_t pos=0; pos<input.size();) {
        uint32_t ch=0;
        const auto count=DeskInbox::CodePoint(input.data()+pos,input.size()-pos,ch);
        const auto start=pos;
        pos+=count ? count : 1;
        if (ch=='\r' || ch=='\n') {
            if (ch=='\r' && pos<input.size() && input[pos]=='\n') ++pos;
            out.emplace_back();
            current=0;
            continue;
        }
        const bool blank=ch=='\t';
        lv_font_glyph_dsc_t glyph{};
        const bool known=count && !blank && ch>=32 && lv_font_get_glyph_dsc(font,&glyph,ch,0);
        const uint32_t shown=blank ? ' ' : known ? ch : '?';
        const int advance=lv_font_get_glyph_width(font,shown,0);
        if (current && current+advance>width) {
            out.emplace_back();
            current=0;
        }
        if (!known) out.back().push_back(static_cast<char>(shown));
        else out.back().append(input,start,count);
        current+=advance;
    }
    return out;
}

void Caption(lv_obj_t* label, const std::string& text, int width) {
    auto lines=Lines(text,width-16);
    if (lines.size()>1) lines.front()+="...";
    Forest::Text(label,lines.front().c_str());
}
}

void ForestInboxUi::Build(lv_obj_t* parent) {
    using namespace Forest;
    root_=Surface(parent,0,0,240,240,Night);
    head_=Label(root_,10,7,220,Gold);
    envelope_=lv_obj_create(root_);
    lv_obj_remove_style_all(envelope_);
    lv_obj_remove_flag(envelope_,LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_size(envelope_,93,56);
    static const lv_point_precise_t frame[]={{1,1},{91,1},{91,54},{1,54},{1,1},{46,31},{91,1}};
    auto* outline=lv_line_create(envelope_);
    lv_line_set_points(outline,frame,sizeof(frame)/sizeof(frame[0]));
    lv_obj_set_style_line_color(outline,lv_color_hex(Mint),0);
    lv_obj_set_style_line_width(outline,2,0);
    title_=Label(root_,12,32,216,Gold);
    body_=Label(root_,12,82,216);
    lv_label_set_long_mode(body_,LV_LABEL_LONG_CLIP);
    next_=Label(root_,12,180,216,Sky);
    hint_=Label(root_,10,213,220,Mint);
    page_number_=Label(root_,165,218,63,Sky,LV_TEXT_ALIGN_RIGHT,&lv_font_montserrat_14);
    for (size_t i=0;i<rows_.size();++i) {
        cards_[i]=Surface(root_,10,48+i*51,220,42,Card,7);
        rows_[i]=Label(cards_[i],10,10,200);
    }
    Hide();
}

void ForestInboxUi::Choose(unsigned layout) {
    using namespace Forest;
    Visible(root_,true);
    if (layout_==layout) return;
    layout_=layout;
    Visible(envelope_,layout==2 || layout==3);
    Visible(title_,layout!=1);
    Visible(body_,true);
    Visible(next_,layout==3);
    Visible(page_number_,layout!=1);
    for (auto* card:cards_) Visible(card,false);
    lv_obj_set_pos(title_,12,layout==2 ? 96 : layout==3 ? 68 : 34);
    lv_obj_set_pos(body_,12,layout==2 ? 127 : layout==3 ? 98 : 82);
    lv_obj_set_pos(envelope_,layout==2 ? 74 : 102,layout==2 ? 35 : 32);
    // A compact icon frees a line for the next reminder.
    lv_obj_set_style_transform_scale_x(envelope_,layout==3 ? 104 : 256,0);
    lv_obj_set_style_transform_scale_y(envelope_,layout==3 ? 104 : 256,0);
    shown_ms_=0;
    last_tick_=lv_tick_get();
    pages_.clear();
}

void ForestInboxUi::Hide() {
    Forest::Visible(root_,false);
    last_tick_=0;
}

void ForestInboxUi::List(const std::vector<DeskMessage>& messages, size_t selected, const char* status) {
    using namespace Forest;
    Choose(1);
    char info[64];
    if (status) snprintf(info,sizeof(info),"来信 %u  %s",unsigned(messages.size()),status);
    else snprintf(info,sizeof(info),"森林来信    %u 封",unsigned(messages.size()));
    Text(head_,info);
    Visible(body_,messages.empty());
    Text(body_,status ? status : "当前没有消息");
    const auto base=selected/3*3;
    for (size_t i=0;i<cards_.size();++i) {
        const auto pos=base+i;
        Visible(cards_[i],pos<messages.size());
        if (pos>=messages.size()) continue;
        const bool active=pos==selected;
        lv_obj_set_style_bg_color(cards_[i],lv_color_hex(active ? Mint : Card),0);
        lv_obj_set_style_text_color(rows_[i],lv_color_hex(active ? Ink : Cream),0);
        Caption(rows_[i],std::string(active ? "> " : "· ")+messages[pos].title,200);
    }
    Text(hint_,messages.empty() ? "BOOT 返回" : "BOOT 查看   音量键选信");
}

void ForestInboxUi::Paginate(const DeskMessage& message, bool alert, bool multiple) {
    pages_.clear();
    const auto headline=Lines(message.title,TextWidth);
    const auto body=Lines(message.text,TextWidth);
    std::vector<std::string> lines;
    if (headline.size()>1) {
        lines=headline;
        lines.emplace_back();
    }
    lines.insert(lines.end(),body.begin(),body.end());
    const size_t per_page=alert ? 3 : 5;
    for (size_t i=0;i<lines.size();i+=per_page) {
        auto& page=pages_.emplace_back();
        for (size_t j=i;j<lines.size() && j<i+per_page;++j) {
            if (j>i) page+='\n';
            page+=lines[j];
        }
    }
    previous_=message;
    shown_ms_=0;
    last_tick_=lv_tick_get();
    if (multiple) Forest::Visible(next_,true);
}

void ForestInboxUi::Read(const DeskMessage& message, bool alert, size_t position, size_t count,
                         const DeskMessage* next, bool saving, const char* error) {
    using namespace Forest;
    const bool multiple=alert && count>1;
    Choose(alert ? (multiple ? 3 : 2) : 4);
    if (pages_.empty() || !(previous_==message)) Paginate(message,alert,multiple);
    const auto now=lv_tick_get();
    if (last_tick_) shown_ms_+=(now-last_tick_);
    last_tick_=now;
    const auto page=shown_ms_/5000%pages_.size();
    char info[64];
    if (alert) snprintf(info,sizeof(info),"新消息   待确认 %u",unsigned(count));
    else snprintf(info,sizeof(info),"来信正文   %u/%u",unsigned(position+1),unsigned(count));
    Text(head_,info);
    Caption(title_,message.title,TextWidth);
    Text(body_,pages_[page].c_str());
    if (next && multiple) Caption(next_,std::string("下一封 ")+next->title,TextWidth);
    snprintf(info,sizeof(info),"%u/%u",unsigned(page+1),unsigned(pages_.size()));
    Text(page_number_,pages_.size()>1 ? info : "");
    Text(hint_,error ? error : saving ? "正在保存" : alert ? "按 BOOT 确认" : "BOOT 返回列表");
}
