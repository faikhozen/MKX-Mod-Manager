#pragma once
#include <cmath>
#include <array>
#include <memory>

namespace Dawn {
struct Point {float x,y,z;};
struct Key {float base, m[12];};
struct Part {unsigned count; Key keys[1800];};
struct Clip {
    Point signature[16];
    std::vector<Point> pool;
    std::vector<Part> parts;
    static constexpr unsigned count=41148;
    bool load(const std::wstring& path) {
        std::unique_ptr<FILE,decltype(&fclose)> f(_wfopen(path.c_str(),L"rb"),fclose);
        if(!f) return false;
        auto read=[&](void* ptr,size_t n){return fread(ptr,1,n,f.get())==n;};
        char magic[8]; unsigned h[4];
        if(!read(magic,8)||memcmp(magic,"DAWN0001",8)||!read(h,sizeof h)||
           h[0]!=count||h[1]!=1334373||h[2]!=151||h[3]!=1800) return false;
        pool.resize(h[1]); parts.resize(h[2]);
        if(!read(signature,sizeof signature)||!read(pool.data(),pool.size()*sizeof(Point))||
           !read(parts.data(),parts.size()*sizeof(Part))||fgetc(f.get())!=EOF) return false;
        unsigned total=0;
        for(auto& p:parts) {
            if(!p.count||p.count>count-total) return false;
            total+=p.count;
            for(auto& k:p.keys) {
                if(!(k.base>=0&&k.base<=pool.size()-p.count)||floorf(k.base)!=k.base) return false;
                for(float x:k.m) if(!std::isfinite(x)) return false;
            }
        }
        return total==count;
    }
    void sample(unsigned frame, Point* dst) const {
        for(auto& p:parts) {
            auto& key=p.keys[frame%1800];
            auto m=key.m;
            auto src=pool.data()+unsigned(key.base);
            for(unsigned i=0;i<p.count;++i) {
                auto v=src[i];
                *dst++={m[0]*v.x+m[1]*v.y+m[2]*v.z+m[3],
                        m[4]*v.x+m[5]*v.y+m[6]*v.z+m[7],
                        m[8]*v.x+m[9]*v.y+m[10]*v.z+m[11]};
            }
        }
    }
};
}
