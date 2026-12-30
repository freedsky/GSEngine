using GsScripting;

namespace ScriptFixture;

// S5 组件访问协议夹具：按类型取组件（强类型 + 通用），读写字段并回读验证。
public sealed class ComponentProbe : Script
{
    [SerializeField] private string targetName = "Box";

    private bool ran;

    public override void Update(float deltaTime)
    {
        if (ran)
        {
            return;
        }
        ran = true;
        EntityRef box = EntityRef.Find(targetName);
        if (!box.IsValid)
        {
            Debug.Log("ComponentProbe:boxMissing");
            return;
        }

        SpriteRendererRef? sprite = box.GetComponent<SpriteRendererRef>("SpriteRenderer");
        Debug.Log($"ComponentProbe:sprite={sprite != null}");
        if (sprite != null)
        {
            var color = sprite.GetColor();
            var size = sprite.GetSize();
            Debug.Log($"ComponentProbe:color={color.R},{color.G},{color.B},{color.A}:size={size.X},{size.Y}:layer={sprite.Layer}");
            sprite.SetColor(0.25f, 0.5f, 0.75f, 1f);
            sprite.Layer = 7;
            sprite.SetSize(64f, 32f);
            var after = sprite.GetColor();
            var afterSize = sprite.GetSize();
            Debug.Log($"ComponentProbe:after={after.R},{after.G},{after.B}:layer={sprite.Layer}:size={afterSize.X},{afterSize.Y}");
        }

        Rigidbody2DRef? rigid = box.GetComponent<Rigidbody2DRef>("Rigidbody2D");
        Debug.Log($"ComponentProbe:rigid={rigid != null}");
        if (rigid != null)
        {
            float before = rigid.GravityScale;
            rigid.GravityScale = 2.5f;
            Debug.Log($"ComponentProbe:gravity={before}->{rigid.GravityScale}");
        }

        UIGraphicRef? ui = box.GetComponent<UIGraphicRef>("UIImage");
        Debug.Log($"ComponentProbe:ui={ui != null}");
        if (ui != null)
        {
            var uiBefore = ui.GetColor();
            ui.SetColor(1f, 0f, 0f, 1f);
            var uiAfter = ui.GetColor();
            Debug.Log($"ComponentProbe:uiColor={uiBefore.R},{uiBefore.G},{uiBefore.B}->{uiAfter.R},{uiAfter.G}");
        }

        ComponentRef? missing = box.GetComponent("NoSuchComponent");
        Debug.Log($"ComponentProbe:missing={missing == null}");

        ComponentRef? generic = box.GetComponent("SpriteRenderer");
        bool setOk = generic != null && generic.SetInt("layer", 9);
        string genericType = generic?.TypeName ?? "null";
        int genericLayer = generic != null ? generic.GetInt("layer") : -1;
        Debug.Log($"ComponentProbe:generic={genericType}:layer={genericLayer}:set={setOk}");
    }
}
