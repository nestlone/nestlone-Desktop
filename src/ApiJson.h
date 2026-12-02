#pragma once
#include <windows.h>
#include <map>
#include <cstdint>
#include <string>
#include <variant>

namespace nestlone::api {
inline std::string Utf8(const std::wstring& value) {
    if(value.empty())return {};
    const int size=WideCharToMultiByte(CP_UTF8,WC_ERR_INVALID_CHARS,value.data(),static_cast<int>(value.size()),nullptr,0,nullptr,nullptr);
    if(!size)return {};
    std::string result(size,'\0');WideCharToMultiByte(CP_UTF8,WC_ERR_INVALID_CHARS,value.data(),static_cast<int>(value.size()),result.data(),size,nullptr,nullptr);return result;
}
inline bool Wide(const std::string& value,std::wstring& result) {
    if(value.empty()){result.clear();return true;}
    const int size=MultiByteToWideChar(CP_UTF8,MB_ERR_INVALID_CHARS,value.data(),static_cast<int>(value.size()),nullptr,0);
    if(!size)return false;
    result.resize(size);MultiByteToWideChar(CP_UTF8,MB_ERR_INVALID_CHARS,value.data(),static_cast<int>(value.size()),result.data(),size);return true;
}
inline std::string Quote(const std::wstring& value) {
    std::string out="\"";
    for(unsigned char c:Utf8(value)) {
        if(c=='"'||c=='\\'){out+='\\';out+=static_cast<char>(c);}
        else if(c<32){const char hex[]="0123456789abcdef";out+="\\u00";out+=hex[c>>4];out+=hex[c&15];}
        else out+=static_cast<char>(c);
    }
    return out+'"';
}
using Value=std::variant<std::wstring,bool>;
using Object=std::map<std::wstring,Value>;
// Requests intentionally accept only flat objects of strings and booleans.
// Nested JSON, duplicate properties, malformed UTF-8 and unpaired surrogates fail closed.
inline bool Parse(const std::string& input,Object& object) {
    std::wstring source;if(!Wide(input,source))return false;
    size_t at=0;
    auto space=[&](){while(at<source.size()&&(source[at]==L' '||source[at]==L'\r'||source[at]==L'\n'||source[at]==L'\t'))++at;};
    auto string=[&](std::wstring& out) {
        if(at>=source.size()||source[at++]!=L'"')return false;
        out.clear();bool closed=false;
        while(at<source.size()) {
            wchar_t c=source[at++];
            if(c==L'"'){closed=true;break;}
            if(c<32)return false;
            if(c==L'\\') {
                if(at>=source.size())return false;
                c=source[at++];
                switch(c) {
                case L'"':case L'\\':case L'/':break;
                case L'b':c=L'\b';break;case L'f':c=L'\f';break;
                case L'n':c=L'\n';break;case L'r':c=L'\r';break;case L't':c=L'\t';break;
                case L'u': {
                    if(source.size()-at<4)return false;
                    unsigned code=0;
                    for(int i=0;i<4;++i) {
                        wchar_t digit=source[at++];int v=digit>=L'0'&&digit<=L'9'?digit-L'0':digit>=L'a'&&digit<=L'f'?digit-L'a'+10:digit>=L'A'&&digit<=L'F'?digit-L'A'+10:-1;
                        if(v<0)return false;code=(code<<4)|v;
                    }
                    c=static_cast<wchar_t>(code);break;
                }
                default:return false;
                }
            }
            out+=c;
        }
        if(!closed)return false;
        for(size_t i=0;i<out.size();++i) {
            if(out[i]>=0xd800&&out[i]<=0xdbff){if(++i>=out.size()||out[i]<0xdc00||out[i]>0xdfff)return false;}
            else if(out[i]>=0xdc00&&out[i]<=0xdfff)return false;
        }
        return true;
    };
    object.clear();space();if(at>=source.size()||source[at++]!=L'{')return false;
    space();if(at<source.size()&&source[at]==L'}'){++at;space();return at==source.size();}
    for(;;) {
        std::wstring key;if(!string(key)||object.count(key))return false;
        space();if(at>=source.size()||source[at++]!=L':')return false;space();
        Value value;
        if(at<source.size()&&source[at]==L'"'){std::wstring text;if(!string(text))return false;value=std::move(text);}
        else if(source.compare(at,4,L"true")==0){value=true;at+=4;}
        else if(source.compare(at,5,L"false")==0){value=false;at+=5;}
        else return false;
        object.emplace(std::move(key),std::move(value));space();
        if(at>=source.size())return false;
        if(source[at]==L'}'){++at;space();return at==source.size();}
        if(source[at++]!=L',')return false;space();
    }
}
inline uint64_t Now() {FILETIME f{};GetSystemTimeAsFileTime(&f);return(uint64_t(f.dwHighDateTime)<<32)|f.dwLowDateTime;}
inline std::wstring Iso(uint64_t ticks) {
    FILETIME ft{static_cast<DWORD>(ticks),static_cast<DWORD>(ticks>>32)};SYSTEMTIME st{};FileTimeToSystemTime(&ft,&st);
    wchar_t result[32]{};swprintf_s(result,L"%04u-%02u-%02uT%02u:%02u:%02uZ",st.wYear,st.wMonth,st.wDay,st.wHour,st.wMinute,st.wSecond);return result;
}
inline bool Time(const std::wstring& text,uint64_t& ticks) {
    if(text.size()!=20&&text.size()!=25)return false;
    if(text[4]!=L'-'||text[7]!=L'-'||text[10]!=L'T'||text[13]!=L':'||text[16]!=L':')return false;
    auto number=[&](size_t offset,size_t length){int n=0;for(size_t i=0;i<length;++i){wchar_t c=text[offset+i];if(c<L'0'||c>L'9')return -1;n=n*10+c-L'0';}return n;};
    const int year=number(0,4),month=number(5,2),day=number(8,2),hour=number(11,2),minute=number(14,2),second=number(17,2);
    if(year<1601||month<1||month>12||day<1||day>31||hour<0||hour>23||minute<0||minute>59||second<0||second>59)return false;
    int offset=0;
    if(text.size()==20){if(text[19]!=L'Z')return false;}
    else {
        int h=number(20,2),m=number(23,2);
        if((text[19]!=L'+'&&text[19]!=L'-')||text[22]!=L':'||h<0||h>14||m<0||m>59||(h==14&&m))return false;
        offset=(h*60+m)*(text[19]==L'+'?1:-1);
    }
    SYSTEMTIME st{};st.wYear=static_cast<WORD>(year);st.wMonth=static_cast<WORD>(month);st.wDay=static_cast<WORD>(day);
    st.wHour=static_cast<WORD>(hour);st.wMinute=static_cast<WORD>(minute);st.wSecond=static_cast<WORD>(second);
    FILETIME ft{};if(!SystemTimeToFileTime(&st,&ft))return false;
    const int64_t raw=static_cast<int64_t>((uint64_t(ft.dwHighDateTime)<<32)|ft.dwLowDateTime);
    const int64_t adjusted=raw-static_cast<int64_t>(offset)*60*10000000;
    if(adjusted<0)return false;
    FILETIME converted{static_cast<DWORD>(adjusted),static_cast<DWORD>(static_cast<uint64_t>(adjusted)>>32)};
    SYSTEMTIME checked{};if(!FileTimeToSystemTime(&converted,&checked)||checked.wYear>9999)return false;
    ticks=static_cast<uint64_t>(adjusted);return true;
}
}
