#include <DirectXPackedVector.h>
#include "dawn_clip.h"
#include <wrl/client.h>
namespace Dawn {
using Microsoft::WRL::ComPtr;
using namespace DirectX::PackedVector;
using Draw=void(STDMETHODCALLTYPE*)(ID3D11DeviceContext*,UINT,UINT,INT);
using Instanced=void(STDMETHODCALLTYPE*)(ID3D11DeviceContext*,UINT,UINT,UINT,INT,UINT);
static Draw drawOriginal=nullptr;
static Instanced instanceOriginal=nullptr;
static Clip clip;
static ID3D11DeviceContext* context=nullptr;
static ComPtr<ID3D11Buffer> source,animated;
static std::atomic<ULONGLONG> start{0};
static unsigned previous=1800;
static std::atomic<unsigned> tick{0};
static UINT sourceStride=0,sourceOffset=0,field=0;
static bool halfFormat=false;
static std::vector<unsigned char> packed;
static std::vector<Point> positions(Clip::count);
static unsigned samples=0;
static bool shaderSource=false;

static bool matches(const unsigned char* data,UINT stride,UINT pos,bool half) {
    for(UINT i=0;i<16;i++) {
        auto p=data+i*stride+pos;
        float got[3],want[3];
        memcpy(want,&clip.signature[i],12);
        if(half) {
            HALF v[3];memcpy(v,p,6);
            for(int j=0;j<3;j++)got[j]=XMConvertHalfToFloat(v[j]);
        } else memcpy(got,p,12);
        for(int j=0;j<3;j++) if(!(fabsf(got[j]-want[j])<=
            (half?0.0011f*fabsf(want[j])+0.001f:0.002f)))return false;
    }
    return true;
}
static bool match(ID3D11Buffer* buffer,UINT stride,UINT offset) {
    D3D11_BUFFER_DESC d{};
    buffer->GetDesc(&d);
    UINT bytes=Clip::count*stride;
    if(offset>d.ByteWidth || d.ByteWidth-offset<bytes) return false;
    ComPtr<ID3D11Device> device;
    context->GetDevice(&device);
    auto read=[&](UINT length, std::vector<unsigned char>& dst){
        ComPtr<ID3D11Buffer> staging;
        D3D11_BUFFER_DESC test{};
        test.ByteWidth=length;test.Usage=D3D11_USAGE_STAGING;
        test.CPUAccessFlags=D3D11_CPU_ACCESS_READ;
        if(FAILED(device->CreateBuffer(&test,nullptr,&staging))) return false;
        D3D11_BOX box={offset,0,0,offset+length,1,1};
        context->CopySubresourceRegion(staging.Get(),0,0,0,0,buffer,0,&box);
        D3D11_MAPPED_SUBRESOURCE m{};
        if(FAILED(context->Map(staging.Get(),0,D3D11_MAP_READ,0,&m))) return false;
        dst.resize(length);memcpy(dst.data(),m.pData,length);
        context->Unmap(staging.Get(),0);
        return true;
    };
    std::vector<unsigned char> prefix,layout;
    if(!read(16*stride,prefix))return false;
    UINT pos=0;
    bool half=false;
    for(;pos+6<=stride;pos+=2) {
        if(pos+12<=stride&&matches(prefix.data(),stride,pos,false))break;
        if(matches(prefix.data(),stride,pos,true)){half=true;break;}
    }
    if(pos+6>stride)return false;
    if((stride!=12||half)&&!read(bytes,layout))return false;
    D3D11_BUFFER_DESC desc{};
    desc.ByteWidth=bytes;desc.BindFlags=D3D11_BIND_VERTEX_BUFFER;
    desc.Usage=D3D11_USAGE_DYNAMIC;desc.CPUAccessFlags=D3D11_CPU_ACCESS_WRITE;
    ComPtr<ID3D11Buffer> next;
    if(FAILED(device->CreateBuffer(&desc,nullptr,&next)))return false;
    shaderSource=false;source=buffer;animated=next;sourceStride=stride;sourceOffset=offset;field=pos;
    packed.swap(layout);halfFormat=half;
    start=GetTickCount64();previous=1800;tick=0;
    Log(L"Dawn: verified Training Room position stream, stride="+std::to_wstring(stride)+
        L" offset="+std::to_wstring(offset)+L" field="+std::to_wstring(field)+(half?L" half":L" float"));
    return true;
}
static bool upload() {
    unsigned frame=tick.load();
    if(previous==frame)return true;
    D3D11_MAPPED_SUBRESOURCE m{};
    if(FAILED(context->Map(animated.Get(),0,D3D11_MAP_WRITE_DISCARD,0,&m)))return false;
    if(packed.empty())clip.sample(frame,static_cast<Point*>(m.pData));
    else {
        clip.sample(frame,positions.data());
        for(unsigned j=0;j<Clip::count;j++){
            auto dest=packed.data()+j*sourceStride+field;
            auto& v=positions[j];
            if(halfFormat){
                HALF xyz[]={XMConvertFloatToHalf(v.x),XMConvertFloatToHalf(v.y),XMConvertFloatToHalf(v.z)};
                memcpy(dest,xyz,6);
            }else memcpy(dest,&v,12);
        }
        memcpy(m.pData,packed.data(),packed.size());
    }
    context->Unmap(animated.Get(),0);
    if(previous==0&&frame!=0)Log(L"Dawn: advancing animation frame "+std::to_wstring(frame));
    previous=frame;
    return true;
}
static ComPtr<ID3D11ShaderResourceView> originalView,motionView;
static ComPtr<ID3D11Buffer> motionResource;
static unsigned viewFrame=1800;
static UINT viewSlot=0;
static bool prepareView(ID3D11ShaderResourceView* view,UINT slot,bool report){
    D3D11_SHADER_RESOURCE_VIEW_DESC vd{};view->GetDesc(&vd);
    if(vd.ViewDimension!=D3D11_SRV_DIMENSION_BUFFER&&vd.ViewDimension!=D3D11_SRV_DIMENSION_BUFFEREX)return false;
    ComPtr<ID3D11Resource> resource;view->GetResource(&resource);
    ComPtr<ID3D11Buffer> buffer;if(FAILED(resource.As(&buffer)))return false;
    D3D11_BUFFER_DESC d{};buffer->GetDesc(&d);
    if(report) Log(L"Dawn: VS buffer slot="+std::to_wstring(slot)+L" bytes="+std::to_wstring(d.ByteWidth)+
        L" format="+std::to_wstring(vd.Format)+L" element="+std::to_wstring(d.StructureByteStride)+
        L" first="+std::to_wstring(vd.Buffer.FirstElement)+L" count="+std::to_wstring(vd.Buffer.NumElements));
    if(d.ByteWidth<6*Clip::count||d.ByteWidth>32*1024*1024)return false;
    UINT element=d.StructureByteStride;
    if(!element)switch(vd.Format){
        case DXGI_FORMAT_R32G32B32A32_FLOAT: case DXGI_FORMAT_R32G32B32A32_UINT:element=16;break;
        case DXGI_FORMAT_R32G32B32_FLOAT:element=12;break;
        case DXGI_FORMAT_R16G16B16A16_FLOAT: case DXGI_FORMAT_R32G32_FLOAT:case DXGI_FORMAT_R32G32_UINT:element=8;break;
        default:element=4;
    }
    UINT off=vd.Buffer.FirstElement*element;
    UINT size=vd.Buffer.NumElements*element;
    bool found=false;
    for(UINT stride:{12u,8u,16u,28u,32u,20u,24u,36u,40u,44u,48u,60u,64u}){
        if(size>=stride*Clip::count&&match(buffer.Get(),stride,off)){found=true;break;}
    }
    if(!found)return false;
    ComPtr<ID3D11Device> dev;context->GetDevice(&dev);
    d.Usage=D3D11_USAGE_DEFAULT;d.CPUAccessFlags=0;d.BindFlags=D3D11_BIND_SHADER_RESOURCE;
    d.MiscFlags&=D3D11_RESOURCE_MISC_BUFFER_STRUCTURED|D3D11_RESOURCE_MISC_BUFFER_ALLOW_RAW_VIEWS;
    ComPtr<ID3D11Buffer> copy;
    ComPtr<ID3D11ShaderResourceView> next;
    if(FAILED(dev->CreateBuffer(&d,nullptr,&copy))||FAILED(dev->CreateShaderResourceView(copy.Get(),&vd,&next)))return false;
    context->CopyResource(copy.Get(),buffer.Get());
    shaderSource=true;motionResource=copy;motionView=next;originalView=view;viewSlot=slot;viewFrame=1800;
    Log(L"Dawn: matched vertex shader resource at slot "+std::to_wstring(slot));
    return true;
}
template<class DrawCall>
static bool renderView(DrawCall call,bool report){
    if(!shaderSource)originalView.Reset();
    if(!originalView||samples<5||samples%120==0){
        if(samples>4&&samples%120!=0&&!originalView)return false;
        ID3D11ShaderResourceView* views[128]{};
        context->VSGetShaderResources(0,128,views);
        bool known=originalView&&views[viewSlot]==originalView.Get();
        if(!known){
            originalView.Reset();
            for(UINT i=0;i<128;++i)if(views[i]&&prepareView(views[i],i,report))break;
        }
        for(auto v:views)if(v)v->Release();
        if(!originalView)return false;
    }
    ComPtr<ID3D11ShaderResourceView> current;
    context->VSGetShaderResources(viewSlot,1,&current);
    if(current.Get()!=originalView.Get()||!upload())return false;
    if(viewFrame!=previous){

        context->CopySubresourceRegion(motionResource.Get(),0,sourceOffset,0,0,animated.Get(),0,nullptr);
        viewFrame=previous;
    }
    context->VSSetShaderResources(viewSlot,1,motionView.GetAddressOf());
    call(0);
    context->VSSetShaderResources(viewSlot,1,current.GetAddressOf());
    return true;
}

struct Streams {
    ID3D11Buffer* b[32]{};
    UINT strides[32]{},offsets[32]{};
    Streams(){context->IAGetVertexBuffers(0,16,b,strides,offsets);}
    ~Streams(){for(auto p:b)if(p)p->Release();}
};
template<class DrawCall>
static void render(ID3D11DeviceContext* ctx,UINT count,INT base,DrawCall call) {
    if(ctx!=context||!dawnStageLoaded.load(std::memory_order_relaxed))return call(base);
    // Exactly 49,750 triangles, regular or 12-control-point patches.
    if(count!=149250&&count!=597000){
        static bool seen=false;
        if(!seen&&count>60000){Log(L"Dawn: indexed scene rendering active, count="+std::to_wstring(count));seen=true;}
        return call(base);
    }
    Streams s;
    bool report=samples++<2;
    if(report)Log(L"Dawn: motion draw count="+std::to_wstring(count)+L" base="+std::to_wstring(base));
    // Rebase every per-vertex stream together for pooled meshes.
    UINT offsets[32]{};
    for(UINT i=0;i<32;i++)if(s.b[i]){
        auto off=static_cast<long long>(s.offsets[i])+static_cast<long long>(base)*s.strides[i];
        if(off<0||off>UINT_MAX)return call(base);
        offsets[i]=UINT(off);
        if(report){
            D3D11_BUFFER_DESC d{};s.b[i]->GetDesc(&d);
            Log(L"Dawn: draw slot "+std::to_wstring(i)+L" stride="+std::to_wstring(s.strides[i])+
                L" bytes="+std::to_wstring(d.ByteWidth)+L" offset="+std::to_wstring(off));
        }
    }
    for(UINT i=0;i<32;i++){
        auto stride=s.strides[i];
        if(!s.b[i]||stride<6||stride>96)continue;
        if(shaderSource||s.b[i]!=source.Get()||stride!=sourceStride||sourceOffset!=offsets[i]){
            if(samples>4 && samples%120!=0)continue;
            if(!match(s.b[i],stride,offsets[i]))continue;
        }
        if(!upload())break;
        ID3D11Buffer* streams[32];memcpy(streams,s.b,sizeof streams);
        streams[i]=animated.Get();offsets[i]=0;
        if(base)ctx->IASetVertexBuffers(0,16,streams,s.strides,offsets);
        else ctx->IASetVertexBuffers(i,1,streams+i,s.strides+i,offsets+i);
        call(0);
        if(base)ctx->IASetVertexBuffers(0,16,s.b,s.strides,s.offsets);
        else ctx->IASetVertexBuffers(i,1,s.b+i,s.strides+i,s.offsets+i);
        return;
    }
    if(!base&&renderView(call,report))return;
    call(base);
}
static void STDMETHODCALLTYPE draw(ID3D11DeviceContext* c,UINT n,UINT first,INT base){
    render(c,n,base,[&](INT b){drawOriginal(c,n,first,b);});
}
static void STDMETHODCALLTYPE instanced(ID3D11DeviceContext* c,UINT n,UINT instances,UINT first,INT base,UINT startInstance){
    if(base)return instanceOriginal(c,n,instances,first,base,startInstance);
    render(c,n,base,[&](INT b){instanceOriginal(c,n,instances,first,b,startInstance);});
}
static void present(){
    auto epoch=start.load();
    if(epoch)tick.store(unsigned((GetTickCount64()-epoch)%60000*30/1000));
}
static void init(ID3D11DeviceContext* ctx,const std::wstring& file){
    if(!ctx||context)return;
    if(!clip.load(file)){Log(L"Dawn: no valid motion file");return;}
    context=ctx;
    auto methods=*reinterpret_cast<void***>(ctx);
    // Developer renderer callbacks for DrawIndexed and DrawIndexedInstanced.
    if(MH_CreateHook(methods[12],(LPVOID)draw,(LPVOID*)&drawOriginal)==MH_OK &&
       MH_EnableHook(methods[12])==MH_OK)Log(L"Dawn: indexed motion renderer ready");
    else Log(L"Dawn: indexed motion renderer unavailable");
    if(MH_CreateHook(methods[20],(LPVOID)instanced,(LPVOID*)&instanceOriginal)==MH_OK &&
       MH_EnableHook(methods[20])==MH_OK)Log(L"Dawn: instanced motion renderer ready");
}
}
