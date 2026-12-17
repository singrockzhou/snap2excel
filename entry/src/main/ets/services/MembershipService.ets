import { common } from '@kit.AbilityKit';
import { preferences } from '@kit.ArkData';
import { BusinessError } from '@kit.BasicServicesKit';
import { hilog } from '@kit.PerformanceAnalysisKit';
import { iap } from '@kit.IAPKit';

const TAG: string = 'Snap2Excel';
const PREF_NAME: string = 's2e_membership';
const KEY_OWNED: string = 'vip_owned';
const KEY_PRODUCT: string = 'vip_product';
const KEY_ORDER: string = 'vip_order';
const KEY_TIME: string = 'vip_time';

/** 早鸟价（元） */
export const PRICE_EARLY: number = 18;
/** 正常价（元） */
export const PRICE_STD: number = 28;
/** 早鸟期总开关：彻底下线早鸟活动时改为 false（届时无条件按正常价 ¥28 展示与售卖） */
export const EARLY_BIRD_ACTIVE: boolean = true;
/** 早鸟价截止日（含当天有效）：2027-02-28 全天有效，2027-03-01 00:00 起自动按正常价 */
const EARLY_BIRD_END_MS: number = new Date(2027, 2, 1).getTime();
/** 早鸟截止日展示文案（与 EARLY_BIRD_END_MS 保持一致） */
export const EARLY_BIRD_END_TEXT: string = '2027年2月28日';
/** 商品 ID：须与 AGC 后台配置的一次性（非消耗型）商品 ID 保持一致 */
export const PRODUCT_EARLY: string = 'snap2excel_vip_early';
export const PRODUCT_STD: string = 'snap2excel_vip_std';

/**
 * 本地联调开关：true 时不拉起真实支付、直接写入会员权益（仅开发验证用，正式构建必须为 false）。
 */
const DEV_MOCK_PURCHASE: boolean = false;

/** 会员状态（一次性买断，非订阅） */
export interface MemberState {
  isMember: boolean;
  earlyBird: boolean;
  productId: string;
  price: number;
  normalPrice: number;
}

/** 购买 / 恢复购买结果 */
export interface PurchaseOutcome {
  ok: boolean;
  message: string;
}

/** IAP 购买数据（inAppPurchaseData JSON 的子集） */
interface PurchaseData {
  productId?: string;
  purchaseToken?: string;
  purchaseOrderId?: string;
  purchaseState?: number;
}

/**
 * 会员服务：一次性买断（非订阅）。
 * - 权益持久化在 preferences（vip_owned），卸载/清数据后可通过“恢复购买”从华为账号找回；
 * - 支付走 IAP Kit 的非消耗型商品（iap.ProductType.NONCONSUMABLE），购买成功后 finishPurchase 确认发货；
 * - 未开通会员时仅“导出 Excel”受限，识别与 Word / PDF 导出免费。
 */
export class MembershipService {
  /** 当前是否处于早鸟期：开关开启且未过截止日（2027-02-28 全天有效） */
  static isEarlyBird(): boolean {
    return EARLY_BIRD_ACTIVE && Date.now() < EARLY_BIRD_END_MS;
  }

  static currentPrice(): number {
    return MembershipService.isEarlyBird() ? PRICE_EARLY : PRICE_STD;
  }

  static currentProductId(): string {
    return MembershipService.isEarlyBird() ? PRODUCT_EARLY : PRODUCT_STD;
  }

  private static buildState(isMember: boolean): MemberState {
    return {
      isMember: isMember,
      earlyBird: MembershipService.isEarlyBird(),
      productId: MembershipService.currentProductId(),
      price: MembershipService.currentPrice(),
      normalPrice: PRICE_STD
    };
  }

  /** 读取本地会员状态 */
  static async load(ctx: common.UIAbilityContext): Promise<MemberState> {
    let owned: boolean = false;
    try {
      const pref = await preferences.getPreferences(ctx, PREF_NAME);
      const v = await pref.get(KEY_OWNED, false);
      owned = v === true;
    } catch (err) {
      hilog.warn(0x0000, TAG, 'membership load failed: %{public}s', JSON.stringify(err));
    }
    return MembershipService.buildState(owned);
  }

  /** 写入 / 清除本地会员权益 */
  private static async saveOwned(ctx: common.UIAbilityContext, owned: boolean,
                                 productId: string, orderId: string): Promise<void> {
    const pref = await preferences.getPreferences(ctx, PREF_NAME);
    await pref.put(KEY_OWNED, owned);
    await pref.put(KEY_PRODUCT, owned ? productId : '');
    await pref.put(KEY_ORDER, owned ? orderId : '');
    await pref.put(KEY_TIME, owned ? Date.now() : 0);
    await pref.flush();
  }

  /**
   * 购买永久会员（一次性买断，非订阅）。
   * 支付成功后调用 finishPurchase 确认发货并写入本地权益。
   */
  static async purchase(ctx: common.UIAbilityContext, productId: string): Promise<PurchaseOutcome> {
    if (DEV_MOCK_PURCHASE) {
      await MembershipService.saveOwned(ctx, true, productId, 'dev_mock_order');
      return { ok: true, message: '已开通永久会员（本地联调模式）' };
    }
    try {
      const param: iap.PurchaseParameter = {
        productId: productId,
        productType: iap.ProductType.NONCONSUMABLE
      };
      const res: iap.PurchaseResult = await iap.purchase(ctx, param);
      let data: PurchaseData = {};
      try {
        data = JSON.parse(res.inAppPurchaseData) as PurchaseData;
      } catch (parseErr) {
        hilog.warn(0x0000, TAG, 'parse purchase data failed: %{public}s', JSON.stringify(parseErr));
      }
      // purchaseState：0 为购买成功；缺省按成功处理；其他（待处理/失败）不解锁
      if (data.purchaseState !== undefined && data.purchaseState !== 0) {
        return { ok: false, message: '支付尚未完成，请稍后在会员页点击“恢复购买”' };
      }
      // 非消耗型商品发货完成后需确认交易，避免订单被自动退款
      if (data.purchaseToken !== undefined && data.purchaseToken !== '' &&
        data.purchaseOrderId !== undefined && data.purchaseOrderId !== '') {
        try {
          const fin: iap.FinishPurchaseParameter = {
            productType: iap.ProductType.NONCONSUMABLE,
            purchaseToken: data.purchaseToken,
            purchaseOrderId: data.purchaseOrderId
          };
          await iap.finishPurchase(ctx, fin);
        } catch (finErr) {
          const fe = finErr as BusinessError;
          // 1001860053：已确认过，可忽略
          if (fe.code !== 1001860053) {
            hilog.warn(0x0000, TAG, 'finishPurchase failed code=%{public}d', fe.code);
          }
        }
      }
      const orderId: string = data.purchaseOrderId !== undefined ? data.purchaseOrderId : '';
      await MembershipService.saveOwned(ctx, true, productId, orderId);
      return { ok: true, message: '已开通永久会员，Excel 导出已解锁' };
    } catch (err) {
      const e = err as BusinessError;
      hilog.error(0x0000, TAG, 'purchase failed code=%{public}d msg=%{public}s',
        e.code, JSON.stringify(e.message));
      return { ok: false, message: MembershipService.describeError(e) };
    }
  }

  /** 恢复购买：查询华为账号下已拥有的一次性会员商品 */
  static async restore(ctx: common.UIAbilityContext): Promise<PurchaseOutcome> {
    if (DEV_MOCK_PURCHASE) {
      return { ok: false, message: '本地联调模式无历史订单' };
    }
    try {
      const param: iap.QueryPurchasesParameter = {
        productType: iap.ProductType.NONCONSUMABLE
      };
      const res: iap.QueryPurchasesResult = await iap.queryOwnedPurchases(ctx, param);
      const list: string[] = res.inAppPurchaseDataList !== undefined ? res.inAppPurchaseDataList : [];
      for (const raw of list) {
        let d: PurchaseData = {};
        try {
          d = JSON.parse(raw) as PurchaseData;
        } catch (parseErr) {
          continue;
        }
        const pid: string = d.productId !== undefined ? d.productId : '';
        const paid: boolean = d.purchaseState === undefined || d.purchaseState === 0;
        if (paid && (pid === PRODUCT_EARLY || pid === PRODUCT_STD)) {
          const orderId: string = d.purchaseOrderId !== undefined ? d.purchaseOrderId : '';
          await MembershipService.saveOwned(ctx, true, pid, orderId);
          return { ok: true, message: '已恢复永久会员权益' };
        }
      }
      return { ok: false, message: '未查询到当前华为账号下的会员购买记录' };
    } catch (err) {
      const e = err as BusinessError;
      hilog.error(0x0000, TAG, 'restore failed code=%{public}d msg=%{public}s',
        e.code, JSON.stringify(e.message));
      return { ok: false, message: MembershipService.describeError(e) };
    }
  }

  /**
   * 启动 / 打开付费墙时的静默恢复：后台查询华为账号下已拥有的会员商品，
   * 查到已支付订单则直接写入本地权益（多端互通：其他设备购买后无需手动点恢复购买）。
   * 不弹窗、不向用户报错——未登录 / 网络异常 / 未开通内购等情况静默跳过，仅记日志。
   * 返回 true 表示恢复成功（调用方据此点亮会员状态）。
   */
  static async silentRestore(ctx: common.UIAbilityContext): Promise<boolean> {
    if (DEV_MOCK_PURCHASE) {
      return false;
    }
    try {
      const param: iap.QueryPurchasesParameter = {
        productType: iap.ProductType.NONCONSUMABLE
      };
      const res: iap.QueryPurchasesResult = await iap.queryOwnedPurchases(ctx, param);
      const list: string[] = res.inAppPurchaseDataList !== undefined ? res.inAppPurchaseDataList : [];
      for (const raw of list) {
        let d: PurchaseData = {};
        try {
          d = JSON.parse(raw) as PurchaseData;
        } catch (parseErr) {
          continue;
        }
        const pid: string = d.productId !== undefined ? d.productId : '';
        const paid: boolean = d.purchaseState === undefined || d.purchaseState === 0;
        if (paid && (pid === PRODUCT_EARLY || pid === PRODUCT_STD)) {
          const orderId: string = d.purchaseOrderId !== undefined ? d.purchaseOrderId : '';
          await MembershipService.saveOwned(ctx, true, pid, orderId);
          hilog.info(0x0000, TAG, 'silent restore ok: %{public}s', pid);
          return true;
        }
      }
    } catch (err) {
      const e = err as BusinessError;
      hilog.warn(0x0000, TAG, 'silent restore skipped code=%{public}d msg=%{public}s',
        e.code, JSON.stringify(e.message));
    }
    return false;
  }

  /** IAP 错误码转可读提示 */
  private static describeError(e: BusinessError): string {
    switch (e.code) {
      case 1001860000:
        return '已取消支付';
      case 1001860002:
        return '支付服务暂不可用：应用尚未开通内购服务，请稍后再试';
      case 1001860003:
        return '商品信息无效：会员商品尚未在应用市场配置完成';
      case 1001860004:
        return '操作过于频繁，请稍后再试';
      case 1001860005:
        return '网络异常，请检查网络后重试';
      case 1001860007:
      case 1001860054:
        return '当前华为账号所在国家或地区暂不支持应用内购买';
      case 1001860050:
        return '请先登录华为账号后再购买';
      case 1001860051:
        return '该账号已购买永久会员，请点击“恢复购买”';
      case 1001860056:
        return '支付被拒绝，请更换支付方式或稍后再试';
      case 1001860057:
      case 1001860058:
        return '当前版本暂不支持支付（仅正式/沙盒测试环境可用）';
      default:
        return `支付失败（错误码 ${e.code}），请稍后重试`;
    }
  }
}
